/******************************************************************************
 * Copyright (c) 2024 Telink Semiconductor (Shanghai) Co., Ltd. ("TELINK")
 * All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 *****************************************************************************/
#ifndef TLX_BT_INIIT_H_
#define TLX_BT_INIIT_H_

#include "compiler.h"

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
#include <zephyr/kernel.h>
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */

#define INIT_OK           (0)
#define INIT_FAILED       (-1)

/**
 * @brief       Telink TLX BLE Controller initialization
 * @param[in]   prx - HCI RX callback
 * @param[in]   ptx -HCI TX callback
 * @return      Status - 0: command succeeded; -1: command failed
 */
int tlx_bt_blc_init(void *prx, void *ptx);

_attribute_no_inline_ void tlx_bt_802154_dual_mode_start(void);

/**
 * @brief       Telink TLX BLE Controller disable 802.15.4 dual mode
 * @return      None
 */
void tlx_bt_802154_dual_mode_disable(void);

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST

/**
 * @brief       Tell whether the BLE link-layer scheduler currently grants the
 *              RF to the 802.15.4 stack.
 *
 * @return      true  - 802.15.4 owns the RF (inside a grant window, or
 *                      802.15.4 owns it permanently after dual_mode_suspend)
 *              false - the RF is owned by BLE
 */
bool tlx_802154_window_is_open(void);

/**
 * @brief       Remaining time in the current 802.15.4 grant window.
 *
 * @return      Remaining microseconds (>= 0) when the RF is currently granted
 *              to 802.15.4 in a time-boxed window,
 *              INT32_MAX when 802.15.4 owns the RF permanently
 *              (after dual_mode_suspend),
 *              -1 when the RF is owned by BLE (no window open).
 *
 *              Consumers about to start an RF transaction use this to defer
 *              it to the next window when the current one cannot hold
 *              CCA + frame + ACK.
 */
int32_t tlx_802154_window_time_left_us(void);

/**
 * @brief       Semaphore posted when the RF becomes available to 802.15.4.
 *
 *              Given from the BLE scheduler's mode-change callback (ISR
 *              context) and from tlx_bt_802154_dual_mode_suspend(). Consumers
 *              block on it with a timeout instead of polling
 *              tlx_802154_window_is_open().
 */
extern struct k_sem zigbee_pump_sem;

#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */

#ifdef CONFIG_PM
/**
 * @brief       Suspend BLE + 802.15.4 coexistence mode: stops the insert task time slot,
 *              802.15.4 keeps RF permanently and no longer relies on the BLE scheduler
 *              to feed time slots. BLE activity must be stopped before/after the call
 *              (e.g. bt_le_adv_stop()).
 * @return      None
 */
void tlx_bt_802154_dual_mode_suspend(void);

/**
 * @brief       Called to resume BLE + 802.15.4 coexistence after dual_mode_suspend.
 *              Reverts 802.15.4 permanent ownership and parks the RF back to BLE mode.
 *              Must be called before re-enabling BLE (bt_enable()).
 * @return      None
 */
void tlx_bt_802154_dual_mode_resume(void);
#endif /* CONFIG_PM */

#endif /* TLX_BT_INIIT_H_ */
