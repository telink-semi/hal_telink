/********************************************************************************************************
 * @file    zigbee_radio.c
 *
 * @brief   This is the source file for zigbee_radio
 *
 * @author  Zigbee Group
 * @date    2026
 *
 * @par     Copyright (c) 2026, Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 *          All rights reserved.
 *
 *          Licensed under the Apache License, Version 2.0 (the "License");
 *          you may not use this file except in compliance with the License.
 *          You may obtain a copy of the License at
 *
 *              http://www.apache.org/licenses/LICENSE-2.0
 *
 *          Unless required by applicable law or agreed to in writing, software
 *          distributed under the License is distributed on an "AS IS" BASIS,
 *          WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *          See the License for the specific language governing permissions and
 *          limitations under the License.
 *
 *******************************************************************************************************/
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include "zigbee_radio.h"
#include "drv_radio.h"
#include "rf/rf_zigbee.h"
#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
#include <zephyr/kernel.h>
#include "tlx_bt_init.h"

/* Zigbee SDK task pump, implemented by apps/zigbee/sampleCommon/app.c */
extern void app_proc(void);
/* OT SubMac "radio in use" flag (updated in SubMac::SetState) */
extern volatile unsigned char subMacRadioBusy;
/* OT SubMac TX state enter/leave counters (for lost-TxDone detection) */
extern volatile unsigned int otTxEnterCnt;
extern volatile unsigned int otTxLeaveCnt;
/* OT TX-done pipeline stage counters (radio.c): sub -> set -> eat -> del */
extern volatile unsigned int otTxSubmitCnt;
extern volatile unsigned int otTxSubmitFailCnt;
extern volatile unsigned int otTxRequeueCnt;
extern volatile unsigned int otTxDoneSetCnt;
extern volatile unsigned int otTxDoneEatCnt;
extern volatile unsigned int otTxDoneDelivCnt;
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */


LOG_MODULE_REGISTER(zb_radio, LOG_LEVEL_DBG);

static bool zb_initialized = false;
static const struct device *dev = NULL;
static uint8_t zb_ieeeAddr[8] = {0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0};

static uint8_t *zigbee_extAddrGet(struct net_if *iface)
{
    struct net_linkaddr *link_addr = net_if_get_link_addr(iface);

    if ((link_addr->type == NET_LINK_IEEE802154) && 
        (link_addr->len == 8)) {
        memcpy(zb_ieeeAddr, link_addr->addr, 8);

        printf("IEEE: %02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x\n",
               zb_ieeeAddr[0], zb_ieeeAddr[1], zb_ieeeAddr[2], zb_ieeeAddr[3],
               zb_ieeeAddr[4], zb_ieeeAddr[5], zb_ieeeAddr[6], zb_ieeeAddr[7]);

        return zb_ieeeAddr;
    }

    return NULL;
}

/* TL721X AON reset-cause registers (analog_afe3v_reg.h in the SDK):
 *   0x35 PM_ANA_REG_WD_CLR_BUF0       bit0 = 1: reboot/power-on, 0: sleep wake
 *   0x3a PM_ANA_REG_POWER_ON_CLR_BUF0 bit0 = 1: reboot, bits[7:1] = reason
 * They are only decoded by pm_update_status_info(), which is not linked in this
 * Zephyr build, and g_pm_status_info lives in .bss (zeroed at every boot), so
 * reading that struct always reports 0x00. Read the registers directly.
 */
#define PM_ANA_REG_WD_CLR_BUF0        0x35
#define PM_ANA_REG_POWER_ON_CLR_BUF0  0x3a

extern unsigned char analog_read_reg8(unsigned char addr);
extern unsigned char wd_32k_get_status(void);

static void zb_reset_cause_dump(void)
{
    unsigned char wd_clr = analog_read_reg8(PM_ANA_REG_WD_CLR_BUF0);
    unsigned char po_clr = analog_read_reg8(PM_ANA_REG_POWER_ON_CLR_BUF0);

    if (!(wd_clr & 0x01)) {
        printf("reset cause: wake from sleep (0x35=0x%02x 0x3a=0x%02x)\n",
               wd_clr, po_clr);
    } else if (po_clr & 0x01) {
        printf("reset cause: software reboot (reason=%u 32k_wdt=%u 0x35=0x%02x 0x3a=0x%02x)\n",
               (unsigned int)(po_clr >> 1), wd_32k_get_status(), wd_clr, po_clr);
    } else {
        printf("reset cause: power-on / nRESET pin (32k_wdt=%u 0x35=0x%02x 0x3a=0x%02x)\n",
               wd_32k_get_status(), wd_clr, po_clr);
    }
}

int zigbee_init(struct net_if *iface)
{
    dev = net_if_get_device(iface);
    if (!dev || !device_is_ready(dev)) {
        LOG_ERR("device not ready");
        return -1;
    }

    zb_reset_cause_dump();

    //zigbee and ot use the same IEEE address,
    //get ieee address from net interface.
    if (!zigbee_extAddrGet(iface)) {
        LOG_ERR("IEEE not found");
        return -1;
    }

    zb_initialized = true;

    return 0;
}

/* IRQ entry points implemented by the Zigbee PHY (stack/ieee802154/phy/phy.c) */
extern void rf_tx_irq_handler(void);
extern void rf_rx_handler(uint8_t *pBuf, bool *acked);

__GENERIC_SECTION(.ram_code) void zigbee_tx_handler(void)
{
    if (!zb_initialized) {
        return;
    }

    rf_tx_irq_handler();
}

__GENERIC_SECTION(.ram_code) void zigbee_rx_handler(uint8_t *pBuf, bool *acked)
{
    if (!zb_initialized) {
        return;
    }

    if (!ZB_RADIO_CRC_OK(pBuf) ||
        !ZB_RADIO_PACKET_LENGTH_OK(pBuf)) {
        return;
    }

    rf_rx_handler(pBuf, acked);
}

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
/*
 * Zigbee task pump.
 *
 * The Zigbee SDK is a cooperative stack: MAC timers, the CSMA state machine and
 * the ZCL tasks are all advanced from app_proc(). With BLE and 802.15.4 sharing
 * one radio, the SDK must not run while the BLE link layer owns the RF, because
 * rf_performCCA()/rf_setTrxState() reprogram the shared front-end. The pump is
 * therefore driven by the BLE scheduler's 802.15.4 slot instead of a busy loop:
 * tlx_switch_to_802154_mode() marks the window open and tlx_switch_to_ble_mode()
 * marks it closed.
 */
#define ZIGBEE_PUMP_STACK_SIZE 8192
/* Numerically larger than CONFIG_OPENTHREAD_THREAD_PRIORITY, i.e. a lower
 * priority, so OpenThread and the 802.15.4 radio driver always preempt the pump.
 */
#define ZIGBEE_PUMP_PRIORITY K_PRIO_PREEMPT(10)

#ifdef CONFIG_NET_L2_OPENTHREAD
BUILD_ASSERT(ZIGBEE_PUMP_PRIORITY > K_PRIO_PREEMPT(CONFIG_OPENTHREAD_THREAD_PRIORITY),
	     "Zigbee pump must run at a lower priority than OpenThread");
#endif

K_THREAD_STACK_DEFINE(zigbee_pump_stack, ZIGBEE_PUMP_STACK_SIZE);
static struct k_thread zigbee_pump_thread_data;

static void zigbee_pump_thread(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    uint32_t wake_cnt = 0;
    uint32_t win_cnt = 0;
    int64_t next_log = k_uptime_get() + 1000;
    int64_t last_iter = k_uptime_get();
    int64_t max_gap = 0;

    while (1) {
        wake_cnt++;

        /*
         * Poll the window state instead of waiting on a wake-up signal: the
         * window can be closed again before this thread is scheduled, which
         * silently drops the wake-up and makes the pump miss whole windows.
         */
        if (tlx_802154_window_is_open()) {
            win_cnt++;

            while (tlx_802154_window_is_open()) {
                app_proc();
                // k_yield();
                k_sleep(K_MSEC(1));
            }
        } else {
            k_sleep(K_MSEC(1));
        }

#if 1
        {
            int64_t now = k_uptime_get();
            int64_t iter = now - last_iter;

            if (iter > max_gap) {
                max_gap = iter;
            }
            last_iter = now;

            if (now >= next_log) {
                /* busy : OT SubMac state sampled periodically (4 = kStateTransmit)
                 * txin/txout : OT TX state enter/leave counters; a growing
                 *              (txin - txout) means a TX completion was lost
                 * maxgap: longest time spent in one outer-loop iteration */
                LOG_INF("zb_pump: wake=%u win=%u busy=%d txin=%u txout=%u sub=%u subf=%u rq=%u set=%u eat=%u del=%u maxgap=%lldms",
                        wake_cnt, win_cnt, (int)subMacRadioBusy,
                        (unsigned int)otTxEnterCnt, (unsigned int)otTxLeaveCnt,
                        (unsigned int)otTxSubmitCnt, (unsigned int)otTxSubmitFailCnt,
                        (unsigned int)otTxRequeueCnt,
                        (unsigned int)otTxDoneSetCnt, (unsigned int)otTxDoneEatCnt,
                        (unsigned int)otTxDoneDelivCnt, (long long)max_gap);
                max_gap = 0;
                next_log += 5000;
            }
        }
#endif
    }
}

void zigbee_pump_start(void)
{
    static bool started;

    if (started) {
        return;
    }
    started = true;

    (void)k_thread_create(&zigbee_pump_thread_data, zigbee_pump_stack,
                          K_THREAD_STACK_SIZEOF(zigbee_pump_stack),
                          zigbee_pump_thread, NULL, NULL, NULL,
                          ZIGBEE_PUMP_PRIORITY, 0, K_NO_WAIT);
    (void)k_thread_name_set(&zigbee_pump_thread_data, "zb_pump");
}
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */
