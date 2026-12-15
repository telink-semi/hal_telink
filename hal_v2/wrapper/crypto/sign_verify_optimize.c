/*
 * Copyright (c) 2025-2026 Telink Semiconductor (Shanghai) Co., Ltd.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// #include "sign_verify_optimize.h"
#include "lib/include/hash/hash.h"
#include "lib/include/pke/pke.h"

#include "lib/include/ske/ske.h"
#include "driver.h"
#include <zephyr/irq.h>
#include <zephyr/sys/printk.h>      /* debug output, see PV_DEBUG_PRINT */

unsigned int mspi_reg_data_lane = FLASH_DREAD_CMD;//single lane
/* DMA based flash read */
dma_config_t flash_sram_dma_reg_config = {
	.dst_req_sel   = 0,//tx req
	.src_req_sel 	= DMA_REG_MSPI_RX,
	.dst_addr_ctrl  = DMA_ADDR_INCREMENT,
	.src_addr_ctrl  = DMA_ADDR_FIX,
	.dstmode 		= DMA_NORMAL_MODE,
	.srcmode 		= DMA_HANDSHAKE_MODE,
	.dstwidth		= DMA_CTR_WORD_WIDTH,//must word
	.srcwidth 		= DMA_CTR_WORD_WIDTH,////must word
	.src_burst_size = 0,
	.read_num_en 	= 0,
	.priority 		= 0,
	.write_num_en	= 0,
	.auto_en 		= 0,//must 0
};


_attribute_ram_code_sec_noinline_ static void mspi_reg_read_dma_ram(dma_chn_e chn,unsigned int cmd,unsigned long addr, unsigned long len, unsigned char *buf){
/* no protection information attached */

	reg_mspi_rxfifo_thres = (reg_mspi_rxfifo_thres &~(FLD_MSPI_RXFIFO_THRES)) | 0x04;

	reg_mspi_ctrl = (unsigned short)cmd;
	mspi_set_reg_ctrl0((cmd >> 16) & 0xff);

	BM_SET(reg_mspi_ctrl0, FLD_SPI_RX_DMA_EN);

	mspi_rx_cnt(len);

	mspi_set_address(addr);

   dma_set_address(chn, reg_mspi_wr_rd_data_adr, (unsigned int)buf);

   dma_set_size(chn, len, DMA_WORD_WIDTH);

   dma_chn_en(chn);


   mspi_set_cmd((cmd >> 24) & 0xff);

//	while(reg_dma_ctr0(chn) & BIT(0));
//  BM_CLR(reg_mspi_ctrl0, FLD_SPI_RX_DMA_EN);

}
unsigned char g_hash_data[2][4096];
volatile unsigned char g_hash_data_cnt=2;
volatile unsigned char g_last_buff=0;
volatile unsigned char g_active_buff=0;
/* =====================================================================
 *  Parallel pipeline: DMA flash read / HASH computation / ECDSA verification.
 *
 *  Rationale:
 *    ecdsa_verify only needs the image hash when it computes e = truncate(E).
 *    If the caller already has the hash (ref_bin_hash), the whole PKE part of
 *    ecdsa_verify (s^-1, u1, u2, public key check, u1*G, u2*Q, point add, x1 mod n)
 *    can start early and overlap with the flash read and the hash computation.
 *
 *    Implementation: the blocking "start hardware + while (wait)" pattern inside
 *    ecdsa_verify / hash_update / hash_final is split into kick + poll steps;
 *    the main loop advances the DMA, HASH and PKE state machines in turn,
 *    the three engines run in parallel and the CPU only feeds and polls them.
 *    The register macros come from pke.h / hash_basic.h (pulled in by driver.h).
 * ===================================================================== */

/* computed image hash differs from the reference image hash */
#define ECDSA_HASH_MISMATCH (ECDSA_VERIFY_FAILED + 1u)

/* SDK rPKE_A/B are real Flash functions in this build. Calculate the
 * same addresses locally; every helper used with XIP off must stay in RAM. */
_attribute_ram_code_sec_noinline_ static unsigned int *parallel_pke_a(unsigned int index, unsigned int step)
{
    return (unsigned int *)(PKE_BASE_ADDR + 0x0400u + index * step);
}
_attribute_ram_code_sec_noinline_ static unsigned int *parallel_pke_b(unsigned int index, unsigned int step)
{
    return (unsigned int *)(PKE_BASE_ADDR + 0x1000u + index * step);
}
_attribute_ram_code_sec_noinline_ static unsigned int parallel_is_zero(const unsigned int *value, unsigned int words)
{
    unsigned int i;
    for (i = 0u; i < words; ++i) {
        if (value[i] != 0u) return 0u;
    }
    return 1u;
}
_attribute_ram_code_sec_noinline_ static unsigned int parallel_integer_check(
    const unsigned int *value, const unsigned int *order, unsigned int words,
    unsigned int ret_zero, unsigned int ret_big, unsigned int ret_success)
{
    if (parallel_is_zero(value, words)) return ret_zero;
    if (uint32_BigNumCmp(value, words, order, words) >= 0) return ret_big;
    return ret_success;
}
_attribute_ram_code_sec_noinline_ static void parallel_subtract_words(
    const unsigned int *a, const unsigned int *b, unsigned int *out, unsigned int words)
{
    unsigned int i, borrow = 0u;
    for (i = 0u; i < words; ++i) {
        unsigned int ai = a[i], bi = b[i];
        unsigned int next_borrow = (ai < bi) || ((borrow != 0u) && (ai == bi));
        out[i] = ai - bi - borrow;
        borrow = next_borrow;
    }
}

/* ======================= Design constraints (do not remove) =======================
 * 1) Running PKE, DMA and HASH in parallel works but is not guaranteed by the
 *    hardware. Measured: if PKE START overlaps a 4 KB DMA burst the engine can
 *    return a false PKE_NO_MODINV(2). This is a bus arbitration phase issue, not
 *    a timing shortage: a pure CPU delay (even an empty noinline call) before the
 *    kick avoids it, while any bus access (reading the stimer) brings it back.
 * 2) Three protection layers are therefore required, do not remove any of them:
 *      a. the pure CPU spin before pke_op_kick() (PKE_KICK_HOLDOFF_LOOPS);
 *      b. the retry in sign_verify_parallel() after draining DMA;
 *      c. the software fallback in MCUboot image_validate.c (prevents bricking).
 * 3) The following changes alter the DMA burst phase or the loop timing and
 *    require a full revalidation (power cycles, temperature, flash part) plus a
 *    new margin check for g_ecdsa_steps and ECDSA_STEP_GUARD:
 *      - PKE_KICK_HOLDOFF_LOOPS (especially setting it to 0);
 *      - the flash part, the MSPI clock or the quad mode;
 * ============================================================================ */

/* Pure CPU spin before the PKE kick: ~3-4 us at 96 MHz / -Os.
 * Do not use delay_us() / k_busy_wait(): they read the 32K stimer and put the
 * PKE START back into the phase that collides with the DMA burst. */
#define PKE_KICK_HOLDOFF_LOOPS   100u

/* Upper bound for the ECDSA state machine steps (guards against a hang).
 * A 1 MB image takes 23492 steps and the value is stable across boots.
 * Do not tighten this to the measured value: steps counts main loop iterations,
 * and a smaller image advances through more iterations per verification.
 * 400000 leaves enough margin for small images and extreme temperatures. */
#define ECDSA_STEP_GUARD         400000u

/* Temporary debug: print one result line after verification.
 * 1 = enabled, 0 = disabled. One line is ~75 characters, ~6.5 ms at 115200. */
#define PV_DEBUG_PRINT   0

/* ---------------- Non-blocking PKE primitives (pke.c start/clear/wait, no wait) ---------------- */
_attribute_ram_code_sec_noinline_ static void pke_op_kick(unsigned int micro_code)
{
    /* Pure CPU spin without any bus access: separates the PKE START from the
     * 4 KB DMA burst. Deterministic version of the empty noinline call. */
    for (volatile unsigned int i = 0u; i < PKE_KICK_HOLDOFF_LOOPS; i++) {
        __asm__ volatile("nop");
    }

    rPKE_MC_PTR   = micro_code;     /* load microcode */
    rPKE_RISR    &= ~1u;            /* clear done flag (write 0), pke_clear_interrupt */
    rPKE_CTRL    |= PKE_START_CALC; /* start */
}
_attribute_ram_code_sec_noinline_ static unsigned int pke_op_done(void)
{
    return (rPKE_RISR & 1u) ? 1u : 0u;  /* pke_wait_till_done poll condition */
}
_attribute_ram_code_sec_noinline_ static unsigned int pke_op_result(void)
{
    return rPKE_RT_CODE & 0x07u;        /* pke_check_rt_code */
}

/* Non-blocking eccp_pointMul: load operands and start, do not wait (as lib pke.c) */
_attribute_ram_code_sec_noinline_ static void ecdsa_point_mul_kick(eccp_curve_t *curve, unsigned int *k, const unsigned int *Px, const unsigned int *Py)
{
    unsigned int step_bytes, step_words;
    unsigned int pWordLen = get_word_len(curve->eccp_p_bitLen);
    unsigned int nWordLen = get_word_len(curve->eccp_n_bitLen);

    /* pure register loads under PKE_LP, non-blocking */
    pke_set_modulus_and_pre_monts(curve->eccp_p, curve->eccp_p_h, curve->eccp_p_n0, get_max_len(curve->eccp_p_bitLen, curve->eccp_n_bitLen));

    step_bytes = pke_get_operand_bytes();
    step_words = step_bytes >> 2;

    pke_load_operand((unsigned int *)(parallel_pke_b(0u, step_bytes)), Px, pWordLen);            /* B0 Px */
    pke_load_operand((unsigned int *)(parallel_pke_b(1u, step_bytes)), Py, pWordLen);            /* B1 Py */
    pke_load_operand((unsigned int *)(parallel_pke_a(5u, step_bytes)), curve->eccp_a, pWordLen); /* A5 a  */
    pke_load_operand((unsigned int *)(parallel_pke_a(4u, step_bytes)), k, nWordLen);             /* A4 k  */
    if (step_words > pWordLen) {
        uint32_clear((unsigned int *)(parallel_pke_b(0u, step_bytes)) + pWordLen, step_words - pWordLen);
        uint32_clear((unsigned int *)(parallel_pke_b(1u, step_bytes)) + pWordLen, step_words - pWordLen);
        uint32_clear((unsigned int *)(parallel_pke_a(5u, step_bytes)) + pWordLen, step_words - pWordLen);
    }
    if (step_words > nWordLen) {
        uint32_clear((unsigned int *)(parallel_pke_a(4u, step_bytes)) + nWordLen, step_words - nWordLen);
    }

    pke_set_exe_cfg(PKE_EXE_ECCP_POINT_MUL);
    pke_op_kick(MICROCODE_PMUL);
}

/* Non-blocking eccp_pointAdd: load operands and start */
_attribute_ram_code_sec_noinline_ static void ecdsa_point_add_kick(eccp_curve_t *curve, unsigned int *P1x, unsigned int *P1y,
                                 unsigned int *P2x, unsigned int *P2y)
{
    unsigned int step_bytes, step_words;
    unsigned int pWordLen = get_word_len(curve->eccp_p_bitLen);

    pke_set_modulus_and_pre_monts(curve->eccp_p, curve->eccp_p_h, curve->eccp_p_n0, get_max_len(curve->eccp_p_bitLen, curve->eccp_n_bitLen));

    step_bytes = pke_get_operand_bytes();
    step_words = step_bytes >> 2;

    pke_load_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), P1x, pWordLen);           /* A0 P1x */
    pke_load_operand((unsigned int *)(parallel_pke_a(1u, step_bytes)), P1y, pWordLen);           /* A1 P1y */
    pke_load_operand((unsigned int *)(parallel_pke_b(0u, step_bytes)), P2x, pWordLen);           /* B0 P2x */
    pke_load_operand((unsigned int *)(parallel_pke_b(1u, step_bytes)), P2y, pWordLen);           /* B1 P2y */
    pke_load_operand((unsigned int *)(parallel_pke_a(5u, step_bytes)), curve->eccp_a, pWordLen); /* A5 a  */
    if (step_words > pWordLen) {
        uint32_clear((unsigned int *)(parallel_pke_a(0u, step_bytes)) + pWordLen, step_words - pWordLen);
        uint32_clear((unsigned int *)(parallel_pke_a(1u, step_bytes)) + pWordLen, step_words - pWordLen);
        uint32_clear((unsigned int *)(parallel_pke_b(0u, step_bytes)) + pWordLen, step_words - pWordLen);
        uint32_clear((unsigned int *)(parallel_pke_b(1u, step_bytes)) + pWordLen, step_words - pWordLen);
        uint32_clear((unsigned int *)(parallel_pke_a(5u, step_bytes)) + pWordLen, step_words - pWordLen);
    }

    pke_set_exe_cfg(PKE_EXE_ECCP_POINT_ADD);
    pke_op_kick(MICROCODE_PADD);
}

/* ---------------- ecdsa_verify asynchronous state machine ---------------- */
#define ECDSA_A_INIT     0   /* parse r/s/key and range check (pure CPU) */
#define ECDSA_A_SINV     1   /* start s^-1 mod n */
#define ECDSA_A_SINV_W   2
#define ECDSA_A_U1       3   /* e from E (pure CPU), start u1 = e*s_inv mod n */
#define ECDSA_A_U1_W     4
#define ECDSA_A_U2       5   /* start u2 = r*s_inv mod n */
#define ECDSA_A_U2_W     6
#define ECDSA_A_PVER     7   /* start public key point validation */
#define ECDSA_A_PVER_W   8
#define ECDSA_A_Q2       9   /* start Q2 = u2*Q */
#define ECDSA_A_Q2_W     10
#define ECDSA_A_Q1       11  /* start Q1 = u1*G */
#define ECDSA_A_Q1_W     12
#define ECDSA_A_PADD     13  /* start Q = Q1 + Q2 */
#define ECDSA_A_PADD_W   14
#define ECDSA_A_MOD      15  /* x1 = Qx mod n (almost always pure CPU) */
#define ECDSA_A_CMP      16  /* compare x1 with r */
#define ECDSA_A_DONE     17
#define ECDSA_A_ERROR    18

typedef struct {
    unsigned char state;
    unsigned int  ret;
    eccp_curve_t *curve;
    unsigned char *E;
    unsigned int  EByteLen;
    unsigned char *pubKey;
    unsigned char *signature;
    /* big number temporaries (little-endian uint32) */
    unsigned int  r[ECCP_MAX_WORD_LEN];
    unsigned int  s[ECCP_MAX_WORD_LEN];
    unsigned int  s_inv[ECCP_MAX_WORD_LEN];
    unsigned int  u1[ECCP_MAX_WORD_LEN];
    unsigned int  u2[ECCP_MAX_WORD_LEN];
    unsigned int  Q1x[ECCP_MAX_WORD_LEN];
    unsigned int  Q1y[ECCP_MAX_WORD_LEN];
    unsigned int  Q2x[ECCP_MAX_WORD_LEN];
    unsigned int  Q2y[ECCP_MAX_WORD_LEN];
    unsigned int  e[ECCP_MAX_WORD_LEN];
    unsigned int  tmp[ECCP_MAX_WORD_LEN];
} ecdsa_async_t;

/* Advance the ecdsa_verify state machine: CPU steps complete immediately,
   PKE steps start and return, the main loop polls again. Returns 1 when done. */


/* Split the original ecdsa_verify while() loop into this polled state machine
 * so the main loop can do other work (flash read, hash) between steps */
volatile unsigned char g_ecdsa_step_debug=0;
volatile unsigned int  g_ecdsa_steps = 0u;   /* debug: ECDSA steps this run */
unsigned int g_parallel_n_bits_seen = 0u;
unsigned int g_parallel_p_bits_seen = 0u;
unsigned int g_parallel_bad_component = 0u; /* 1: r, 2: s */

__attribute__((optimize("no-jump-tables")))
_attribute_ram_code_sec_noinline_ static unsigned int ecdsa_async_step(ecdsa_async_t *v)
{
    unsigned int nByteLen, nWordLen, pByteLen, pWordLen;
    unsigned int step_bytes, step_words, ret;
    eccp_curve_t *curve = v->curve;

    g_parallel_n_bits_seen = curve->eccp_n_bitLen;
    g_parallel_p_bits_seen = curve->eccp_p_bitLen;
    if (g_parallel_n_bits_seen != 256u || g_parallel_p_bits_seen != 256u) {
        v->ret = ECDSA_INVALID_INPUT;
        v->state = ECDSA_A_ERROR;
        return v->ret;
    }
    nByteLen = get_byte_len(curve->eccp_n_bitLen);
    nWordLen = get_word_len(curve->eccp_n_bitLen);
    pByteLen = get_byte_len(curve->eccp_p_bitLen);
    pWordLen = get_word_len(curve->eccp_p_bitLen);

    for (;;) {
        switch (v->state) {
        case ECDSA_A_INIT:
        	  g_ecdsa_step_debug =1;
            /* 1) check r in [1, n-1] */
            v->r[nWordLen - 1u] = 0u;
            reverse_byte_array(v->signature, (unsigned char *)v->r, nByteLen);
            ret = parallel_integer_check(v->r, curve->eccp_n, nWordLen, ECDSA_ZERO_ALL, ECDSA_INTEGER_TOO_BIG, ECDSA_SUCCESS);
            if (ECDSA_SUCCESS != ret) { g_parallel_bad_component = 1u; v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }

            /* 2) check s in [1, n-1] */
            v->s[nWordLen - 1u] = 0u;
            reverse_byte_array(v->signature + nByteLen, (unsigned char *)v->s, nByteLen);
            ret = parallel_integer_check(v->s, curve->eccp_n, nWordLen, ECDSA_ZERO_ALL, ECDSA_INTEGER_TOO_BIG, ECDSA_SUCCESS);
            if (ECDSA_SUCCESS != ret) { g_parallel_bad_component = 2u; v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }

            /* 3) parse the public key coordinates (kept in Q2x/Q2y) */
            v->Q2x[pWordLen - 1u] = 0u;
            reverse_byte_array(v->pubKey, (unsigned char *)v->Q2x, pByteLen);
            v->Q2y[pWordLen - 1u] = 0u;
            reverse_byte_array(v->pubKey + pByteLen, (unsigned char *)v->Q2y, pByteLen);
            v->state = ECDSA_A_SINV;
            continue;

        case ECDSA_A_SINV:
        	  g_ecdsa_step_debug =2;
            /* 4) tmp = s^-1 mod n (non-blocking pke_modinv) */
            step_bytes = pke_set_operand_width(get_valid_bits(curve->eccp_n, nWordLen));
            step_words = step_bytes >> 2;
            pke_load_operand((unsigned int *)(parallel_pke_b(3u, step_bytes)), curve->eccp_n, nWordLen);   /* B3 modulus */
            pke_load_operand((unsigned int *)(parallel_pke_b(0u, step_bytes)), v->s, nWordLen);            /* B0 a */
            if (step_words > nWordLen) {
                uint32_clear((unsigned int *)(parallel_pke_b(3u, step_bytes)) + nWordLen, step_words - nWordLen);
                uint32_clear((unsigned int *)(parallel_pke_b(0u, step_bytes)) + nWordLen, step_words - nWordLen);
            }
            pke_op_kick(MICROCODE_MODINV);
            v->state = ECDSA_A_SINV_W;
            return 0u;   /* not finished yet */

        case ECDSA_A_SINV_W:
        	  g_ecdsa_step_debug =3;
            if (!pke_op_done()) return 0u;  /* keep polling */
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            pke_read_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->s_inv, nWordLen);
            v->state = ECDSA_A_U1;
            continue;

        case ECDSA_A_U1:
        	  g_ecdsa_step_debug =4;
            /* 5) e = truncate_left(E), e = e mod n (pure CPU, as ecdsa_verify) */
            /* This interface accepts P-256/SHA256 only. Avoid the SDK's
             * Flash-resident generic Big_Div2n helper. */
            if (v->EByteLen != 32u) {
                v->ret = ECDSA_INVALID_INPUT;
                v->state = ECDSA_A_ERROR;
                return v->ret;
            }
            reverse_byte_array(v->E, (unsigned char *)v->e, 32u);
            if (uint32_BigNumCmp(v->e, nWordLen, curve->eccp_n, nWordLen) >= 0) {
                parallel_subtract_words(v->e, curve->eccp_n, v->e, nWordLen);
            }

            /* 6) u1 = e * s_inv mod n (load modulus + NON_MONT, start MODMUL) */
            ret = pke_set_modulus_and_pre_monts(curve->eccp_n, curve->eccp_n_h, curve->eccp_n_n0, curve->eccp_n_bitLen);
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            pke_set_exe_cfg(PKE_EXE_CFG_ALL_NON_MONT);
            step_bytes = pke_get_operand_bytes();
            step_words = step_bytes >> 2;
            pke_load_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->e, nWordLen);       /* A0 e */
            pke_load_operand((unsigned int *)(parallel_pke_b(0u, step_bytes)), v->s_inv, nWordLen);   /* B0 s_inv */
            if (step_words > nWordLen) {
                uint32_clear((unsigned int *)(parallel_pke_a(0u, step_bytes)) + nWordLen, step_words - nWordLen);
                uint32_clear((unsigned int *)(parallel_pke_b(0u, step_bytes)) + nWordLen, step_words - nWordLen);
            }
            pke_op_kick(MICROCODE_MODMUL);
            v->state = ECDSA_A_U1_W;
            return 0u;

        case ECDSA_A_U1_W:
        	  g_ecdsa_step_debug =5;
            if (!pke_op_done()) return 0u;
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            pke_read_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->u1, nWordLen);
            v->state = ECDSA_A_U2;
            continue;

        case ECDSA_A_U2:
        	  g_ecdsa_step_debug =6;
            /* 7) u2 = r * s_inv mod n (modulus/EXE reused, same as the original) */
            step_bytes = pke_get_operand_bytes();
            step_words = step_bytes >> 2;
            pke_load_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->r, nWordLen);       /* A0 r */
            pke_load_operand((unsigned int *)(parallel_pke_b(0u, step_bytes)), v->s_inv, nWordLen);   /* B0 s_inv */
            if (step_words > nWordLen) {
                uint32_clear((unsigned int *)(parallel_pke_a(0u, step_bytes)) + nWordLen, step_words - nWordLen);
                uint32_clear((unsigned int *)(parallel_pke_b(0u, step_bytes)) + nWordLen, step_words - nWordLen);
            }
            pke_op_kick(MICROCODE_MODMUL);
            v->state = ECDSA_A_U2_W;
            return 0u;

        case ECDSA_A_U2_W:
        	  g_ecdsa_step_debug =7;
            if (!pke_op_done()) return 0u;
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            pke_read_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->u2, nWordLen);
            v->state = ECDSA_A_PVER;
            continue;

        case ECDSA_A_PVER:
        	  g_ecdsa_step_debug =8;
            /* 8) public key point validation (Q2x/Q2y hold the key), non-blocking */
            ret = pke_set_modulus_and_pre_monts(curve->eccp_p, curve->eccp_p_h, curve->eccp_p_n0, get_max_len(curve->eccp_p_bitLen, curve->eccp_n_bitLen));
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            step_words = step_bytes >> 2;
            pke_load_operand((unsigned int *)(parallel_pke_b(0u, step_bytes)), v->Q2x, pWordLen);            /* B0 Px */
            pke_load_operand((unsigned int *)(parallel_pke_b(1u, step_bytes)), v->Q2y, pWordLen);            /* B1 Py */
            pke_load_operand((unsigned int *)(parallel_pke_a(5u, step_bytes)), curve->eccp_a, pWordLen);     /* A5 a */
            pke_load_operand((unsigned int *)(parallel_pke_a(4u, step_bytes)), curve->eccp_b, pWordLen);     /* A4 b */
            if (step_words > pWordLen) {
                uint32_clear((unsigned int *)(parallel_pke_b(0u, step_bytes)) + pWordLen, step_words - pWordLen);
                uint32_clear((unsigned int *)(parallel_pke_b(1u, step_bytes)) + pWordLen, step_words - pWordLen);
                uint32_clear((unsigned int *)(parallel_pke_a(5u, step_bytes)) + pWordLen, step_words - pWordLen);
                uint32_clear((unsigned int *)(parallel_pke_a(4u, step_bytes)) + pWordLen, step_words - pWordLen);
            }
            pke_set_exe_cfg(PKE_EXE_ECCP_POINT_VER);
            pke_op_kick(MICROCODE_PVER);
            v->state = ECDSA_A_PVER_W;
            return 0u;

        case ECDSA_A_PVER_W:
        	  g_ecdsa_step_debug =9;
            if (!pke_op_done()) return 0u;
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }   /* PKE_NOT_ON_CURVE */
            v->state = ECDSA_A_Q2;
            continue;

        case ECDSA_A_Q2:
        	  g_ecdsa_step_debug =10;
            /* 9) Q2 = u2 * Q (most expensive step, runs with the hash) */
        	ecdsa_point_mul_kick(curve, v->u2, v->Q2x, v->Q2y);
            v->state = ECDSA_A_Q2_W;
            return 0u;

        case ECDSA_A_Q2_W:
        	  g_ecdsa_step_debug =11;
            if (!pke_op_done()) return 0u;
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            pke_read_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->Q2x, pWordLen);
            pke_read_operand((unsigned int *)(parallel_pke_a(1u, step_bytes)), v->Q2y, pWordLen);
            if (0u != parallel_is_zero(v->u1, nWordLen)) {
                /* u1 == 0: result is Q2, use its x coordinate for pke_mod */
                uint32_copy(v->Q1x, v->Q2x, pWordLen);
                v->state = ECDSA_A_MOD;
            } else {
                v->state = ECDSA_A_Q1;
            }
            continue;

        case ECDSA_A_Q1:
        	  g_ecdsa_step_debug =12;
            /* 10) Q1 = u1 * G */
        	ecdsa_point_mul_kick(curve, v->u1, curve->eccp_Gx, curve->eccp_Gy);
            v->state = ECDSA_A_Q1_W;
            return 0u;

        case ECDSA_A_Q1_W:
        	  g_ecdsa_step_debug =13;
            if (!pke_op_done()) return 0u;
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            pke_read_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->Q1x, pWordLen);
            pke_read_operand((unsigned int *)(parallel_pke_a(1u, step_bytes)), v->Q1y, pWordLen);
            v->state = ECDSA_A_PADD;
            continue;

        case ECDSA_A_PADD:
        	  g_ecdsa_step_debug =14;
            /* 11) Q = Q1 + Q2 (as eccp_pointAdd_safe) */
            if ((0 == uint32_BigNumCmp(v->Q1x, pWordLen, v->Q2x, pWordLen)) &&
                (0 == uint32_BigNumCmp(v->Q1y, pWordLen, v->Q2y, pWordLen))) {
                /* Q1 == Q2: Q = 2*Q1 through PMUL(k=2) */
                step_bytes = pke_get_operand_bytes();
                uint32_clear((unsigned int *)(parallel_pke_a(4u, step_bytes)), nWordLen);
                ((unsigned int *)(parallel_pke_a(4u, step_bytes)))[0] = 2u;
                ecdsa_point_mul_kick(curve, (unsigned int *)(parallel_pke_a(4u, step_bytes)), v->Q1x, v->Q1y);
                v->state = ECDSA_A_PADD_W;
                return 0u;
            } else if (0 == uint32_BigNumCmp(v->Q1x, pWordLen, v->Q2x, pWordLen)) {
                /* Q1 == -Q2: point at infinity, verification fails */
                v->ret = PKE_NO_MODINV;
                v->state = ECDSA_A_ERROR;
                return PKE_NO_MODINV;
            } else {
                ecdsa_point_add_kick(curve, v->Q1x, v->Q1y, v->Q2x, v->Q2y);
                v->state = ECDSA_A_PADD_W;
                return 0u;
            }

        case ECDSA_A_PADD_W:
        	  g_ecdsa_step_debug =15;
            if (!pke_op_done()) return 0u;
            ret = pke_op_result();
            if (PKE_SUCCESS != ret) { v->ret = ret; v->state = ECDSA_A_ERROR; return ret; }
            step_bytes = pke_get_operand_bytes();
            pke_read_operand((unsigned int *)(parallel_pke_a(0u, step_bytes)), v->Q1x, pWordLen);
            pke_read_operand((unsigned int *)(parallel_pke_a(1u, step_bytes)), v->Q1y, pWordLen);
            v->state = ECDSA_A_MOD;
            continue;

        case ECDSA_A_MOD:
        	  g_ecdsa_step_debug =16;
            /* 12) x1 = Qx mod n; for secp256r1 Qx < n is the fast CPU path */
            /* For P-256, Qx < p < 2*n. One CPU subtraction computes
             * Qx mod n and avoids pke_mod's Flash-resident generic helper. */
            if (uint32_BigNumCmp(v->Q1x, pWordLen, curve->eccp_n, nWordLen) < 0) {
                uint32_copy(v->tmp, v->Q1x, nWordLen);
            } else {
                parallel_subtract_words(v->Q1x, curve->eccp_n, v->tmp, nWordLen);
            }
            v->state = ECDSA_A_CMP;
            continue;

        case ECDSA_A_CMP:
        	  g_ecdsa_step_debug =17;
            /* 13) compare x1 with r */
            if (0 != uint32_BigNumCmp(v->tmp, nWordLen, v->r, nWordLen)) {
                v->ret = ECDSA_VERIFY_FAILED;
                v->state = ECDSA_A_ERROR;
                return ECDSA_VERIFY_FAILED;
            }
            v->ret = ECDSA_SUCCESS;
            v->state = ECDSA_A_DONE;
            return 1u;

        case ECDSA_A_DONE:
        	  g_ecdsa_step_debug =18;
            return 1u;

        case ECDSA_A_ERROR:

        default:
        	  g_ecdsa_step_debug =20;
            return (0u != v->ret) ? v->ret : ECDSA_INVALID_INPUT;
        }
    }
}

/* ---------------- Non-blocking hash state machine (feed one block at a time) ---------------- */
typedef struct {
    HASH_CTX *ctx;
    const unsigned char *src;       /* message pointer of the current update */
    unsigned int blocks_left;       /* whole blocks left in this update */
    unsigned int remainder_bytes;   /* bytes of the partial block (buffered) */
    unsigned char *digest;          /* hash_final output */
    unsigned char state;            /* 0 = idle/done, 1 = engine busy */
} hash_async_t;

/* Feed one block and start the engine (non-blocking hash_calc_blocks)
   Note: the iterator is written once per update (see hash_async_update_start),
   the hardware keeps the chaining state between blocks, do not rewrite it. */
_attribute_ram_code_sec_noinline_ static void hash_async_start_block(HASH_CTX *ctx, const unsigned char *msg)
{
    hash_input_msg_u8(msg, ctx->block_byte_len);
    hash_start_calculate(ctx);   /* the first block sets the IV */
}

/* Start one hash_update (non-blocking; return value as in the library) */
_attribute_ram_code_sec_noinline_ static unsigned int hash_async_update_start(hash_async_t *h, HASH_CTX *ctx, const unsigned char *msg, unsigned int msg_bytes)
{
    unsigned int count, rem, left;

    if ((NULL == ctx)) {
        return HASH_BUFFER_NULL;
    } else if ((NULL == msg) || (0U == msg_bytes)) {
        h->state = 0U;
        return HASH_SUCCESS;
    }

    /* a partial block stayed buffered (should not happen here), use blocking path */
    left = (unsigned char)(ctx->total[0] % (ctx->block_byte_len));
    if (0U != left) {
        unsigned int ret = hash_update(ctx, msg, msg_bytes);
        h->state = 0U;
        return ret;
    }
#ifdef CONFIG_HASH_SUPPORT_MUL_THREAD
    ctx->status.busy = 1U;
    hash_set_cpu_mode();
    hash_set_last_block(0);
    hash_set_alg(ctx->alg);
#endif
    if (0U != (hash_total_byte_len_add_uint32(ctx->total, (ctx->block_byte_len) / 32U, msg_bytes))) {
        return HASH_LEN_OVERFLOW;
    }

    count = msg_bytes / (ctx->block_byte_len);
    rem   = msg_bytes % (ctx->block_byte_len);

    h->ctx = ctx;
    h->src = msg;
    h->blocks_left = count;
    h->remainder_bytes = rem;
    h->state = 0U;

    if (0U != count) {
        h->state = 1U;
#ifdef CONFIG_HASH_SUPPORT_MUL_THREAD
        if (1u != ctx->first_update_flag) {
            hash_set_iterator(ctx->iterator, ctx->iterator_word_len);
        }
#endif
        hash_async_start_block(ctx, msg);
    } else {
        /* shorter than a block: buffer it all, hash_final handles it */
        if (0U != rem) {
            memcpy_(ctx->hash_buffer, msg, rem);
        }
        ctx->status.busy = 0U;
    }
    return HASH_SUCCESS;
}

/* Poll one hash_update; returns 1 when this update finished */
_attribute_ram_code_sec_noinline_ static unsigned int hash_async_update_poll(hash_async_t *h)
{
    HASH_CTX *ctx = h->ctx;

    if (0U == h->state) return 1U;
    if (0U == (rHASH_SR2 & 1u)) return 0U;   /* engine still running */
    rHASH_SR2 = 0u;                          /* clear done flag (hash_wait_till_done) */

    if (--h->blocks_left) {
        h->src += ctx->block_byte_len;

        hash_async_start_block(ctx, h->src);   /* feed the next block immediately */

        return 0U;
    }
    if (0U != h->remainder_bytes) {
        memcpy_(ctx->hash_buffer, h->src + ctx->block_byte_len, h->remainder_bytes);
    }
#ifdef CONFIG_HASH_SUPPORT_MUL_THREAD
    hash_get_iterator((unsigned char *)(ctx->iterator), ctx->iterator_word_len);   /* save iterator */
#endif
    h->state = 0U;
    ctx->status.busy= 0U;
    return 1U;
}

/* Start hash_final (non-blocking) */
_attribute_ram_code_sec_noinline_ static unsigned int hash_final_async_start(hash_async_t *h, HASH_CTX *ctx, unsigned char *digest)
{
    unsigned char tmp;

    if ((NULL == ctx) || (NULL == digest)) {
        return HASH_BUFFER_NULL;
    }
#ifdef CONFIG_HASH_SUPPORT_MUL_THREAD
    hash_set_cpu_mode();
    hash_disable_interruption();
    hash_set_alg(ctx->alg);
#endif
    /* program the total message length, the hardware pads it */
    hash_set_msg_total_byte_len(ctx->total, (ctx->block_byte_len) / 32U);
    ctx->finish_flag = 1u;
    tmp = (unsigned char)(ctx->total[0] % (ctx->block_byte_len));

    h->ctx = ctx;
    h->digest = digest;
    h->state = 1U;
#ifdef CONFIG_HASH_SUPPORT_MUL_THREAD
    if (1u != ctx->first_update_flag) {
        hash_set_iterator(ctx->iterator, ctx->iterator_word_len);
    }
#endif
    hash_set_last_block(1);
    hash_input_msg_u8(ctx->hash_buffer, tmp);
    hash_start_calculate(ctx);
    return HASH_SUCCESS;
}

/* Poll hash_final; returns 1 when the digest is ready */
_attribute_ram_code_sec_noinline_ static unsigned int hash_final_async_poll(hash_async_t *h)
{
    if (0U == h->state) return 1U;
    if (0U == (rHASH_SR2 & 1u)) return 0U;
    rHASH_SR2 = 0u;
    hash_get_iterator(h->digest, (h->ctx->digest_byte_len) >> 2);
    memset_((unsigned char *)h->ctx, 0, sizeof(HASH_CTX));
    h->state = 0U;
    return 1U;
}

/* ---------------- DMA flash read state machine (double buffered) ---------------- */
typedef struct {
    unsigned int base;         /* start flash address */
    unsigned int  cycle_4k;     /* number of whole 4K blocks */
    unsigned int  leftlen;      /* bytes of the trailing partial 4K block */
    unsigned int  total_chunks; /* cycle_4k + (leftlen?1:0) */
    unsigned int  next_chunk;   /* index of the next chunk to read */
    unsigned int chn;          /* DMA channel in use (= buffer index) */
    unsigned int dma_busy;         /* transfer in flight */
    unsigned int all_done;
} dma_async_t;

/* Advance the DMA state machine; buf_state[2]: 0 = free, 2 = filled for hash */
volatile unsigned int g_dma_addr=0;
volatile unsigned int g_dma_chn=0;
volatile unsigned char g_dma_debug[256]={0};
volatile unsigned char g_dma_debug_flag=0;
volatile unsigned int g_dma_debug1[256]={0};
volatile unsigned char g_dma_debug1_flag=0;
_attribute_ram_code_sec_noinline_ static unsigned int dma_async_step(dma_async_t *d, volatile unsigned char *buf_state)
{
    if (d->all_done) return 1u;

    if (d->dma_busy) {
        if (reg_dma_ctr0(d->chn) & BIT(0)) {
            return 0u;   /* transfer in progress */
        }
        BM_CLR(reg_mspi_ctrl0, FLD_SPI_RX_DMA_EN);
        buf_state[d->chn] = 2u;   /* buffer filled, hand it to the hash task */
        d->dma_busy = 0u;
        d->next_chunk++;
    }

    if (d->next_chunk >= d->total_chunks) {
        d->all_done = 1u;
        return 1u;
    }


    /* start the next transfer (alternates with the hash task) */
    {
    	g_dma_debug[g_dma_debug_flag] = d->next_chunk;   /* both DMA channels done before hash consumed the buffer */
    	g_dma_debug_flag++;
        unsigned int chn = d->next_chunk & 1u;
        unsigned long addr;
        unsigned int len;

        if (0u != buf_state[chn]) {
            return 0u;   /* target buffer not released by the hash task yet */
        }
        if (d->next_chunk < d->cycle_4k) {
            len = 4096u;
            addr = d->base + ((unsigned long)d->next_chunk << 12);
        } else {
            len = d->leftlen;
            addr = d->base + ((unsigned long)d->cycle_4k << 12);
        }
        g_dma_addr= addr;
        g_dma_chn = chn;
        g_dma_debug1[g_dma_debug1_flag]= g_dma_addr;
        g_dma_debug1_flag++;

       // while(1);
        mspi_reg_read_dma_ram(chn, mspi_reg_data_lane, addr, len, (unsigned char *)g_hash_data[chn]);

        d->chn = chn;
        d->dma_busy = 1u;

    }
    return 0u;
}

/* ---------------- Hash task: consumes DMA buffers in order ---------------- */
typedef struct {
    unsigned int  chunk_idx;    /* current chunk index */
    unsigned int  total_chunks;
    unsigned int  cycle_4k;
    unsigned int  leftlen;
    unsigned char consuming_chn; /* buffer (= DMA channel) being hashed */
    unsigned char active;        /* 1: a buffer is being hashed */
} hash_task_t;
volatile unsigned int g_hash_debug1=0;
volatile unsigned int g_hash_debug2=0;
volatile unsigned char g_task_step=0;
_attribute_ram_code_sec_noinline_ static unsigned int hash_task_step(hash_task_t *t, hash_async_t *h, volatile unsigned char *buf_state, HASH_CTX *ctx)
{
    if (t->chunk_idx >= t->total_chunks) {
        return 1u;
    }
    if (t->active) {
        if (!hash_async_update_poll(h)) {
        	// gpio_set_high_level(GPIO_PA3);
        	// gpio_set_low_level(GPIO_PA3);
            return 0u;
        }
        // gpio_set_high_level(GPIO_PA2);
        // gpio_set_low_level(GPIO_PA2);
        t->active = 0u;
        buf_state[t->consuming_chn] = 0u;   /* release the buffer to DMA */
        t->chunk_idx++;
        if (t->chunk_idx >= t->total_chunks) {
            return 1u;
        }
    }

    {
    	g_hash_debug2++;  /* hash task had to wait for the next 4K chunk */
        unsigned int chn = t->chunk_idx & 1u;
        unsigned int size;
        if (2u != buf_state[chn]) {
            return 0u;   /* chunk not filled by DMA yet */
        }
        g_hash_debug1++;
        if (t->chunk_idx < t->cycle_4k) {
            size = 4096u;
        } else {
            size = t->leftlen;
        }

        hash_async_update_start(h, ctx, (const unsigned char *)g_hash_data[chn], size);
        t->consuming_chn = chn;
        if (0u != h->state) {
            t->active = 1u;
        } else {
            /* trailing partial chunk: finish immediately */
            buf_state[chn] = 0u;
            t->chunk_idx++;
        }
    }
    return (t->chunk_idx >= t->total_chunks) ? 1u : 0u;
}

/* ---------------- Main pipeline: DMA + HASH + ECDSA together ---------------- */
/* How the three engines work together */
/* Debug entry point for this pipeline */

volatile unsigned char g_debug=0;
volatile unsigned int g_total_chunks_debug=0;
unsigned char g_computed_bin_hash[32]={0};
/* MCUboot reads these snapshots after the driver restores XIP. */
unsigned int g_parallel_ecdsa_state = 0u;
unsigned int g_parallel_ecdsa_ret = 0u;
unsigned int g_parallel_hash_equal = 2u; /* 2: comparison not completed */
unsigned int g_ecdsa_retry_cnt = 0u;     /* hardware failure retries */
unsigned int g_parallel_sig_r_nonzero = 0u;
unsigned int g_parallel_sig_s_nonzero = 0u;

/* Mutable static objects reside in RAM. Copy all pointees, not just the
 * curve descriptor, before stopping XIP. This path is P-256 only. */
static eccp_curve_t parallel_curve_ram;
static unsigned int parallel_curve_words[8][8];
#if (defined(PKE_LP) || defined(PKE_SECURE) || defined(PKE_UHP_ECC))
static unsigned int parallel_curve_n0[2];
#endif
#if (defined(PKE_HP) || defined(PKE_UHP) || defined(PKE_UHP_ECC))
static unsigned int parallel_half_g[2][8];
#endif
static unsigned char parallel_pubkey_ram[64];
static unsigned char parallel_signature_ram[64];
static unsigned char parallel_ref_hash_ram[32];

static unsigned int parallel_prepare_ram_inputs(const unsigned char *pub_key,
                                               const unsigned char *sign,
                                               const unsigned char *ref_hash)
{
    unsigned int i;
    const eccp_curve_t *src = secp256r1;
    if (pub_key == NULL || sign == NULL || ref_hash == NULL) {
        return ECDSA_POINTER_NULL;
    }
    if (src->eccp_p_bitLen != 256u || src->eccp_n_bitLen != 256u) {
        return ECDSA_INVALID_INPUT;
    }
    parallel_curve_ram = *src;
#define COPY_CURVE_FIELD(field, index) \
    do { \
        if (src->field == NULL) return ECDSA_INVALID_INPUT; \
        uint32_copy(parallel_curve_words[index], src->field, 8u); \
        parallel_curve_ram.field = parallel_curve_words[index]; \
    } while (0)
    COPY_CURVE_FIELD(eccp_p, 0);
    COPY_CURVE_FIELD(eccp_p_h, 1);
    COPY_CURVE_FIELD(eccp_a, 2);
    COPY_CURVE_FIELD(eccp_b, 3);
    COPY_CURVE_FIELD(eccp_Gx, 4);
    COPY_CURVE_FIELD(eccp_Gy, 5);
    COPY_CURVE_FIELD(eccp_n, 6);
    COPY_CURVE_FIELD(eccp_n_h, 7);
#undef COPY_CURVE_FIELD
#if (defined(PKE_LP) || defined(PKE_SECURE) || defined(PKE_UHP_ECC))
    if (src->eccp_p_n0 == NULL || src->eccp_n_n0 == NULL) {
        return ECDSA_INVALID_INPUT;
    }
    parallel_curve_n0[0] = src->eccp_p_n0[0];
    parallel_curve_n0[1] = src->eccp_n_n0[0];
    parallel_curve_ram.eccp_p_n0 = &parallel_curve_n0[0];
    parallel_curve_ram.eccp_n_n0 = &parallel_curve_n0[1];
#endif
#if (defined(PKE_HP) || defined(PKE_UHP) || defined(PKE_UHP_ECC))
    if (src->eccp_half_Gx == NULL || src->eccp_half_Gy == NULL) {
        return ECDSA_INVALID_INPUT;
    }
    uint32_copy(parallel_half_g[0], src->eccp_half_Gx, 8u);
    uint32_copy(parallel_half_g[1], src->eccp_half_Gy, 8u);
    parallel_curve_ram.eccp_half_Gx = parallel_half_g[0];
    parallel_curve_ram.eccp_half_Gy = parallel_half_g[1];
#endif
    memcpy_(parallel_pubkey_ram, pub_key, sizeof(parallel_pubkey_ram));
    memcpy_(parallel_signature_ram, sign, sizeof(parallel_signature_ram));
    memcpy_(parallel_ref_hash_ram, ref_hash, sizeof(parallel_ref_hash_ram));
    g_parallel_sig_r_nonzero = 0u;
    g_parallel_sig_s_nonzero = 0u;
    for (i = 0u; i < 32u; ++i) {
        g_parallel_sig_r_nonzero |= parallel_signature_ram[i];
        g_parallel_sig_s_nonzero |= parallel_signature_ram[i + 32u];
    }
    g_parallel_sig_r_nonzero = (g_parallel_sig_r_nonzero != 0u);
    g_parallel_sig_s_nonzero = (g_parallel_sig_s_nonzero != 0u);
    return ECDSA_SUCCESS;
}
_attribute_ram_code_sec_noinline_ unsigned int sign_verify_parallel(unsigned int data_adr, unsigned int data_size,
                                         unsigned char *pub_key, unsigned char *sign,
                                         unsigned char *ref_bin_hash
                                         )
{
    unsigned int  cycle_4k = data_size >> 12;
    unsigned int  leftlen  = data_size & 0xfff;
    unsigned int  total_chunks = cycle_4k + ((0u != leftlen) ? 1u : 0u);
    unsigned char hash_all_done = 0u;
    unsigned char final_started = 0u;
    unsigned char final_done    = 0u;
    unsigned char ecdsa_failed  = 0u;
    SHA256_CTX hash_ctx[1];
    unsigned char *computed_bin_hash=g_computed_bin_hash;
    /* boot runs single threaded; keep the state machines static (small stack) */
    static ecdsa_async_t ecdsa;
    static dma_async_t   dma_asy;
    static hash_async_t  hash_asy;
    static hash_task_t   hash_task;
    static volatile unsigned char buf_state[2];

    eccp_curve_t *curve = &parallel_curve_ram;
    unsigned int prepare_ret;
    unsigned int irq_key;

    g_parallel_ecdsa_state = ECDSA_A_INIT;
    g_parallel_ecdsa_ret = ECDSA_SUCCESS;
    g_parallel_hash_equal = 2u;
    g_parallel_n_bits_seen = 0u;
    g_parallel_p_bits_seen = 0u;
    g_parallel_bad_component = 0u;
    g_parallel_sig_r_nonzero = 0u;
    g_parallel_sig_s_nonzero = 0u;
    g_ecdsa_steps = 0u;
    prepare_ret = parallel_prepare_ram_inputs(pub_key, sign, ref_bin_hash);
    if (prepare_ret != ECDSA_SUCCESS) {
        g_parallel_ecdsa_ret = prepare_ret;
        return prepare_ret;
    }
    prepare_ret = hash_init(hash_ctx, HASH_SHA256);
    if (prepare_ret != HASH_SUCCESS) {
        return prepare_ret;
    }

    /* DMA enable + configuration (DMA0/DMA1 = g_hash_data[0]/[1] buffers) */
    reg_rst1 |= FLD_RST1_DMA;
    reg_clk_en1 |= FLD_CLK1_DMA_EN;
    dma_config(DMA0, &flash_sram_dma_reg_config);
    dma_config(DMA1, &flash_sram_dma_reg_config);

    /* initialise the three state machines */
    ecdsa.state    = ECDSA_A_INIT;
    ecdsa.ret      = ECDSA_SUCCESS;
    ecdsa.curve    = curve;
    ecdsa.E        = parallel_ref_hash_ram;
    ecdsa.EByteLen = 32u;
    ecdsa.pubKey   = parallel_pubkey_ram;
    ecdsa.signature = parallel_signature_ram;

    dma_asy.base        = data_adr;
    dma_asy.cycle_4k    = cycle_4k;
    dma_asy.leftlen     = leftlen;
    dma_asy.total_chunks = total_chunks;
    dma_asy.next_chunk  = 0u;
    dma_asy.chn         = 0u;
    dma_asy.dma_busy        = 0u;
    dma_asy.all_done    = 0u;

    hash_task.chunk_idx     = 0u;
    hash_task.total_chunks  = total_chunks;
    hash_task.cycle_4k      = cycle_4k;
    hash_task.leftlen       = leftlen;
    hash_task.consuming_chn = 0u;
    hash_task.active        = 0u;

    hash_asy.state = 0u;
    buf_state[0] = 0u;
    buf_state[1] = 0u;

    /* ECDSA is no longer serialised in front: DMA / HASH / PKE run together.
     * The race is handled by the CPU spin before the PKE kick, the loop exit
     * condition and the retry. Diagnosed on 2026-12-08: the earlier hang was
     * a flash memcpy/memset inside the window (memcpy_ mapped to libc then). */

    /* start: DMA reads flash, HASH computes */
    g_total_chunks_debug = total_chunks;
    /* Zephyr timer/ISR code may live in Flash. Hold interrupts until XIP
     * is restored. This pipeline polls DMA/HASH and needs no ISR. */
    irq_key = irq_lock();
    /* hash_start_calculate normally reads the IV from Flash on its first
     * block. Seed the IV now, while XIP is still enabled, and preserve it
     * in the RAM context for the multi-thread HASH interface. */
    hash_set_cpu_mode();
    hash_disable_interruption();
    hash_set_alg(hash_ctx->alg);
    hash_set_last_block(0);
    hash_set_iv(hash_ctx->alg, hash_ctx->iterator_word_len);
    hash_get_iterator((unsigned char *)hash_ctx->iterator, hash_ctx->iterator_word_len);
    hash_ctx->first_update_flag = 0u;
    DISABLE_BTB;
    mspi_stop_xip();
    if (0u != total_chunks) {
        dma_async_step(&dma_asy, buf_state);
    }

    g_debug++;
    /* main loop: advance the DMA / HASH / PKE state machines */
    while (1) {
                if(hash_task.active ==0){
                	 dma_async_step(&dma_asy, buf_state);                     /* 1. DMA read */
                }
    	        if (!hash_all_done) {                                    /* 2. hash */
    	            hash_all_done = hash_task_step(&hash_task, &hash_asy, buf_state, hash_ctx);
    	        }/* one block (4096 bytes) per iteration */

    	        if (hash_all_done && !final_done) {
    	            if (!final_started) {
    	                hash_final_async_start(&hash_asy, hash_ctx, computed_bin_hash);
    	                final_started = 1u;
    	            } else {
    	                final_done = hash_final_async_poll(&hash_asy);
    	            }
    	        }/* hash result is checked above */

        /* 3. ECDSA (PKE): bounded number of steps to avoid a hang */
        if (!ecdsa_failed && (ECDSA_A_DONE != ecdsa.state) && (ECDSA_A_ERROR != ecdsa.state)) {
            if (++g_ecdsa_steps > ECDSA_STEP_GUARD) {
                ecdsa.ret   = ECDSA_INVALID_INPUT;
                ecdsa.state = ECDSA_A_ERROR;
            } else {
                ecdsa_async_step(&ecdsa);
            }
        }
        if (ECDSA_A_ERROR == ecdsa.state) {
            ecdsa_failed = 1u;
        }

        /* leave only when the hash is done and ECDSA finished (DONE or ERROR),
         * otherwise the signature could go unverified */
        if (final_done && (ecdsa_failed || (ECDSA_A_DONE == ecdsa.state))) {
            break;
        }
    }
    mspi_set_xip_en();
    ENABLE_BTB;
    reg_rst1 &= ~FLD_RST1_DMA;
    reg_clk_en1 &= ~FLD_CLK1_DMA_EN;
    irq_unlock(irq_key);

    /* hardware race recovery: rerun ECDSA only on failure.
     * DMA is off and XIP is restored, so PKE owns the bus: same environment
     * as the serial case; the hash result stays valid, no flash re-read. */
    if (ecdsa_failed) {
        unsigned int retry_guard = 0u;

        g_ecdsa_retry_cnt++;
        ecdsa.state   = ECDSA_A_INIT;
        ecdsa.ret     = ECDSA_SUCCESS;
        ecdsa_failed  = 0u;
        g_parallel_bad_component = 0u;

        while ((ECDSA_A_DONE != ecdsa.state) && (ECDSA_A_ERROR != ecdsa.state)) {
            if (++retry_guard > ECDSA_STEP_GUARD) {
                ecdsa.ret   = ECDSA_INVALID_INPUT;
                ecdsa.state = ECDSA_A_ERROR;
                break;
            }
            ecdsa_async_step(&ecdsa);
        }
        if (ECDSA_A_ERROR == ecdsa.state) {
            ecdsa_failed = 1u;
        }
    }

    g_parallel_ecdsa_state = ecdsa.state;
    g_parallel_ecdsa_ret = ecdsa.ret;
    g_parallel_hash_equal = (0 == memcmp(computed_bin_hash, parallel_ref_hash_ram, 32));

#if PV_DEBUG_PRINT
    /* XIP restored, DMA off, interrupts on: UART is safe here */
    printk("PV st=%u ret=0x%x heq=%u steps=%u retry=%u chunks=%u\n",
           g_parallel_ecdsa_state,   /* 17=DONE, 18=ERROR, 1..16=running */
           g_parallel_ecdsa_ret,     /* 0=OK, 0x2=NO_MODINV, 0x54=sig, 0x55=hash */
           g_parallel_hash_equal,
           g_ecdsa_steps,            /* steps of the first pass */
           g_ecdsa_retry_cnt,        /* 0 = first pass worked, >0 = retried */
           g_total_chunks_debug);
#endif

    if (ecdsa_failed) {
        return ecdsa.ret; /* Preserve the actual SDK error. */
    }
    /* compare the computed image hash with the reference one */
    if (!g_parallel_hash_equal) {
        return ECDSA_HASH_MISMATCH;
    }
    return ECDSA_SUCCESS;
}