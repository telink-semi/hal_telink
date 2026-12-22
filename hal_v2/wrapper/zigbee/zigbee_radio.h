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

extern int zigbee_radio_init(struct net_if *iface);
void zigbee_tx_handler(void);
void zigbee_rx_handler(uint8_t *pBuf, bool *acked);

#endif  /* ZIGBEE_RADIO_H */