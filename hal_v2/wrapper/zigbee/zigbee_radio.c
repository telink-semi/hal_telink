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

int zigbee_radio_init(struct net_if *iface)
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
