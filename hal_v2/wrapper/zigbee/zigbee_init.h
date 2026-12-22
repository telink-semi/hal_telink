/********************************************************************************************************
 * @file    zigbee_init.h
 *
 * @brief   This is the header file for zigbee_init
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
#ifndef ZIGBEE_INIT_H
#define ZIGBEE_INIT_H

#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief       Semaphore posted when the RF becomes available to 802.15.4.
 *
 *              Given from the BLE scheduler's mode-change callback (ISR
 *              context) and from tlx_bt_802154_dual_mode_suspend(). Consumers
 *              block on it with a timeout instead of polling
 *              tlx_802154_window_is_open().
 */
extern struct k_sem zigbee_sem;

void zigbee_init(void);
void zigbee_suspend(void);
void zigbee_resume(void);

#ifdef __cplusplus
}
#endif

#endif /* ZIGBEE_INIT_H */