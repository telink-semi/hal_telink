/********************************************************************************************************
 * @file    zigbee_radio.h
 *
 * @brief   This is the header file for zigbee_radio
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
#ifndef ZIGBEE_RADIO_H
#define ZIGBEE_RADIO_H

#include <zephyr/net/net_if.h>

extern int zigbee_init(struct net_if *iface);
void zigbee_tx_handler(void);
void zigbee_rx_handler(uint8_t *pBuf, bool *acked);

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
/**
 * @brief Start the Zigbee task pump (app_proc()).
 *
 * The pump only runs while the BLE link-layer scheduler has granted the RF to
 * 802.15.4, so BLE and Zigbee never program the shared radio at the same time.
 * Call it after app_init() has initialized the Zigbee SDK task queue.
 */
void zigbee_pump_start(void);

/**
 * @brief Suspend / resume the Zigbee task pump.
 *
 * The pump is suspended for the whole BLE-owned half of each coexistence
 * period (called from the BLE scheduler's mode-change callbacks, ISR context),
 * so no Zigbee MAC code can reprogram the shared front-end while BLE owns it.
 * Before zigbee_pump_start() both calls are no-ops.
 */
void zigbee_pump_suspend(void);
void zigbee_pump_resume(void);
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */

#endif  /* ZIGBEE_RADIO_H */