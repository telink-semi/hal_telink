/********************************************************************************************************
 * @file    zigbee_init.c
 *
 * @brief   This is the source file for zigbee_init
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
#include "zigbee_init.h"
#include "zb_common.h"
#include "app.h"
#include <zephyr/kernel.h>

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
#include "tlx_bt_init.h"
extern void tlx_prepare_802154_channel(uint16_t channel);
#else
static inline bool tlx_802154_window_is_open(void)
{
    return true;
}

static inline void tlx_prepare_802154_channel(uint16_t channel)
{
    ARG_UNUSED(channel);
}
#endif

/*
 * Zigbee task thread.
 *
 * The Zigbee SDK is a cooperative stack: MAC timers, the CSMA state machine and
 * the ZCL tasks are all advanced from app_proc(). With BLE and 802.15.4 sharing
 * one radio, the SDK must not run while the BLE link layer owns the RF, because
 * rf_performCCA()/rf_setTrxState() reprogram the shared front-end. The pump is
 * therefore driven by the BLE scheduler's 802.15.4 slot instead of a busy loop:
 * tlx_switch_to_802154_mode() marks the window open and posts zigbee_sem,
 * tlx_switch_to_ble_mode() marks it closed.
 */
#define ZIGBEE_THREAD_STACK_SIZE 8192
/* Numerically larger than CONFIG_OPENTHREAD_THREAD_PRIORITY, i.e. a lower
 * priority, so OpenThread and the 802.15.4 radio driver always preempt the pump.
 */
#define ZIGBEE_THREAD_PRIORITY K_PRIO_PREEMPT(10)

#ifdef CONFIG_NET_L2_OPENTHREAD
BUILD_ASSERT(ZIGBEE_THREAD_PRIORITY > K_PRIO_PREEMPT(CONFIG_OPENTHREAD_THREAD_PRIORITY),
	     "Zigbee pump thread must run at a lower priority than OpenThread");
#endif

K_THREAD_STACK_DEFINE(zigbee_thread_stack, ZIGBEE_THREAD_STACK_SIZE);
static struct k_thread zigbee_thread_data;

/* Posted whenever the RF becomes (or stays permanently) available to 802.15.4,
 * so the Zigbee task pump can block instead of polling the window state.
 * k_sem_give() is ISR-safe: the mode-change callbacks run in the BLE scheduler.
 */
K_SEM_DEFINE(zigbee_sem, 0, 1);

static bool zigbee_task_created = false;

static void zigbee_thread(void *p1, void *p2, void *p3)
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
            // (void)k_sem_take(&zigbee_sem, K_MSEC(1));
        } else {
            /*
             * Block until tlx_switch_to_802154_mode() opens the next window.
             * k_sem_give() is latched in the semaphore, so a grant that
             * arrives before this thread is scheduled is not lost.
             */
            (void)k_sem_take(&zigbee_sem, K_FOREVER);
        }
    }
}

static void zigbee_task_init(void)
{
    if (zigbee_task_created) {
        return;
    }

    (void)k_thread_create(&zigbee_thread_data, zigbee_thread_stack,
                          K_THREAD_STACK_SIZEOF(zigbee_thread_stack),
                          zigbee_thread, NULL, NULL, NULL,
                          ZIGBEE_THREAD_PRIORITY, 0, K_NO_WAIT);
    (void)k_thread_name_set(&zigbee_thread_data, "zb_thread");

    zigbee_task_created = true;
}

/*
 * Suspend the pump for the whole BLE-owned half of each coexistence period,
 * exactly like the OpenThread threads. Without this, app_proc() keeps running
 * after the window closed and Zigbee MAC callbacks (ACK/TX-done timeouts,
 * RX-mode restores) would reprogram the shared front-end while BLE owns it.
 * Called from the BLE scheduler's mode-change callbacks (ISR context).
 */
void zigbee_suspend(void)
{
    if (zigbee_task_created) {
        k_thread_suspend(&zigbee_thread_data);
    }
}

void zigbee_resume(void)
{
    if (zigbee_task_created) {
        k_thread_resume(&zigbee_thread_data);
    }
}

void zigbee_init(void)
{
    app_init(SYSTEM_BOOT);

    printf("Zigbee init: is factory new: %d\n", zb_isDeviceFactoryNew());
    printf("Flash addr: MAC [%x], CFG [%x]\n", g_u32MacFlashAddr, g_u32CfgFlashAddr);

    /* Each BLE -> 802.15.4 window re-initializes the shared RF and only gets
     * its channel back from the 802.15.4 driver's current_channel. Seed it
     * with Zigbee's channel so the stack can receive before Thread is
     * started (otherwise it stays on the RF reset frequency).
     */
    if (zb_isDeviceFactoryNew()) {
        tlx_prepare_802154_channel(DEFAULT_CHANNEL);
    } else {
        tlx_prepare_802154_channel(rf_getChannel());
    }

    zigbee_task_init();
}
