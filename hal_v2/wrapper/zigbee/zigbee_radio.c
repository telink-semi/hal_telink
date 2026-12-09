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

        LOG_INF("IEEE: %02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x\n",
               zb_ieeeAddr[0], zb_ieeeAddr[1], zb_ieeeAddr[2], zb_ieeeAddr[3],
               zb_ieeeAddr[4], zb_ieeeAddr[5], zb_ieeeAddr[6], zb_ieeeAddr[7]);

        return zb_ieeeAddr;
    }

    return NULL;
}

int zigbee_init(struct net_if *iface)
{
    dev = net_if_get_device(iface);
    if (!dev || !device_is_ready(dev)) {
        LOG_ERR("device not ready");
        return -1;
    }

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
 * tlx_switch_to_802154_mode() marks the window open and posts zigbee_pump_sem,
 * tlx_switch_to_ble_mode() marks it closed.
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

    while (1) {
        if (tlx_802154_window_is_open()) {
            app_proc();

            /*
             * Pace the pump while the window stays open. With permanent
             * 802.15.4 ownership the window never closes, so the timeout -
             * not a grant - is what drives app_proc() there.
             */
            // (void)k_sem_take(&zigbee_pump_sem, K_MSEC(1));
        } else {
            /*
             * Block until tlx_switch_to_802154_mode() opens the next window.
             * k_sem_give() is latched in the semaphore, so a grant that
             * arrives before this thread is scheduled is not lost.
             */
            (void)k_sem_take(&zigbee_pump_sem, K_FOREVER);
        }
    }
}

static bool zigbee_pump_created;

/*
 * Suspend the pump for the whole BLE-owned half of each coexistence period,
 * exactly like the OpenThread threads. Without this, app_proc() keeps running
 * after the window closed and Zigbee MAC callbacks (ACK/TX-done timeouts,
 * RX-mode restores) would reprogram the shared front-end while BLE owns it.
 * Called from the BLE scheduler's mode-change callbacks (ISR context).
 */
void zigbee_pump_suspend(void)
{
	if (zigbee_pump_created) {
		k_thread_suspend(&zigbee_pump_thread_data);
	}
}

void zigbee_pump_resume(void)
{
	if (zigbee_pump_created) {
		k_thread_resume(&zigbee_pump_thread_data);
	}
}

void zigbee_pump_start(void)
{
    if (zigbee_pump_created) {
        return;
    }

    (void)k_thread_create(&zigbee_pump_thread_data, zigbee_pump_stack,
                          K_THREAD_STACK_SIZEOF(zigbee_pump_stack),
                          zigbee_pump_thread, NULL, NULL, NULL,
                          ZIGBEE_PUMP_PRIORITY, 0, K_NO_WAIT);
    (void)k_thread_name_set(&zigbee_pump_thread_data, "zb_pump");

    /* Set after k_thread_create(): a suspend request must never target an
     * uninitialized thread object. The caller runs at a higher priority, so
     * the new thread cannot run before this flag is set.
     */
    zigbee_pump_created = true;
}
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */
