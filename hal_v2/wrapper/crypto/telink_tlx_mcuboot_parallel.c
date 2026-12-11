/*
 * Copyright (c) 2026 Telink Semiconductor
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Provided by sign_verify_optimize.c (ported parallel driver) */
extern unsigned int sign_verify_parallel(unsigned int data_adr, unsigned int data_size,
                                         unsigned char *pub_key, unsigned char *sign,
                                         unsigned char *ref_bin_hash);
extern unsigned char g_computed_bin_hash[32];

/*
 * Parallel interface between MCUboot and the hardware.
 * pub_key: raw 64 bytes (x||y), sign: raw 64 bytes (r||s), ref_hash: 32 bytes.
 * Returns 0 when the signature is valid and the recomputed hash equals ref_hash.
 */
int telink_tlx_sha_ecdsa_verify_parallel(uint32_t img_addr, uint32_t img_size,
                                         const uint8_t *pub_key, const uint8_t *sig,
                                         const uint8_t *ref_hash)
{
	return (int)sign_verify_parallel(img_addr, img_size,
					 (unsigned char *)pub_key,
					 (unsigned char *)sig,
					 (unsigned char *)ref_hash);
}

/* Fill MCUboot out_hash with the hash computed by the driver */
int telink_tlx_get_computed_hash(uint8_t *out, size_t out_len)
{
	if (out == NULL || out_len < sizeof(g_computed_bin_hash)) {
		return -1;
	}
	memcpy(out, g_computed_bin_hash, sizeof(g_computed_bin_hash));
	return 0;
}