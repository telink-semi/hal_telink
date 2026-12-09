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
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(tlx_bt_init, LOG_LEVEL_INF);

#include "zephyr/bluetooth/buf.h"
#include <zephyr/storage/flash_map.h>
#include "stack/ble/ble.h"
#include "stack/ble/ble_format.h"
#include "tlx_bt_buffer.h"
#include "tlx_bt_init.h"
#include "tlx_bt_flash.h"
#ifdef CONFIG_BT_CHANNEL_SOUNDING
#include "tlx_bt_cs.h"
#endif
#include "tl_rf_power.h"

#ifdef CONFIG_PM
#include "ext_driver/ext_pm.h"
#endif /* CONFIG_PM */

#if CONFIG_TL_BLE_CTRL_EXT_ADV

/** Number of Supported Advertising Sets, no exceed "ADV_SETS_NUMBER_MAX" */
#define APP_ADV_SETS_NUMBER CONFIG_TL_BLE_CTRL_EXT_ADV_SETS_NUM

/** Maximum Advertising Data Length,   (if legacy ADV, max length 31 bytes is enough) */
#define APP_MAX_LENGTH_ADV_DATA CONFIG_TL_BLE_CTRL_EXT_ADV_DATA_LEN_MAX

/** Maximum Scan Response Data Length, (if legacy ADV, max length 31 bytes is enough) */
#define APP_MAX_LENGTH_SCAN_RESPONSE_DATA CONFIG_TL_BLE_CTRL_EXT_ADV_SCAN_DATA_LEN_MAX

_attribute_ble_data_retention_ u8 app_advSet_buffer[ADV_SET_PARAM_LENGTH * APP_ADV_SETS_NUMBER];
_attribute_ble_data_retention_ u8 app_advData_buffer[APP_MAX_LENGTH_ADV_DATA * APP_ADV_SETS_NUMBER];
_attribute_ble_data_retention_ u8
	app_scanRspData_buffer[APP_MAX_LENGTH_SCAN_RESPONSE_DATA * APP_ADV_SETS_NUMBER];

#endif /* CONFIG_TL_BLE_CTRL_EXT_ADV */

#if CONFIG_TL_BLE_CTRL_PER_ADV

/** Number of Supported Periodic Advertising Sets, no exceed "PERIODIC_ADV_NUMBER_MAX" */
#define APP_PER_ADV_SETS_NUMBER CONFIG_TL_BLE_CTRL_PER_ADV_SETS_NUM

/** Maximum Periodic Advertising Data Length */
#define APP_MAX_LENGTH_PER_ADV_DATA CONFIG_TL_BLE_CTRL_PER_ADV_DATA_LEN_MAX

_attribute_ble_data_retention_ u8
	app_perdAdvSet_buffer[PERD_ADV_PARAM_LENGTH * APP_PER_ADV_SETS_NUMBER];
_attribute_ble_data_retention_ u8
	app_perdAdvData_buffer[APP_MAX_LENGTH_PER_ADV_DATA * APP_PER_ADV_SETS_NUMBER];

#endif /* CONFIG_TL_BLE_CTRL_PER_ADV */

/** a temporary method to set exit latency which can be set in header files */
#define SUSPEND_EXIT_LATENCY_US		(1000U)
/*!< Not used for now */
#define DEEPRETN_EXIT_LATENCY_US	(0U)

/**
 * @brief       Telink TLX BLE Controller initialization
 * @param[in]   prx - HCI RX callback
 * @param[in]   ptx -HCI TX callback
 * @return      Status - 0: command succeeded; -1: command failed
 */
#ifndef TLK_ONLY_BLE_HOST
int tlx_bt_blc_init(void *prx, void *ptx)
{
	/* random number generator must be initiated here(in the beginning of user_init_nromal).
	 * When deepSleep retention wakeUp, no need initialize again */
	random_generator_init();

	/* for 512K Flash, mac_address equals to 0x76000
	 * for 1M   Flash, mac_address equals to 0xFF000 */
	u8 ble_mac[BLE_ADDR_LEN];

	tlx_bt_blc_mac_init(ble_mac);

	blc_ll_initBasicMCU();

	blc_ll_initStandby_module(ble_mac);

	blc_ll_initLegacyAdvertising_module(); // adv module: 		 mandatory for BLE slave,

	blc_ll_initInitiating_module(); // initiate module: 	 mandatory for BLE master

	blc_ll_initAclConnection_module();
#ifdef CONFIG_BT_CENTRAL
	blc_ll_initLegacyScanning_module(); // scan module: 		 mandatory for BLE master
	blc_ll_initAclMasterRole_module();
#endif /* CONFIG_BT_CENTRAL */
#ifdef CONFIG_BT_PERIPHERAL
	blc_ll_initAclSlaveRole_module();
#endif /* CONFIG_BT_PERIPHERAL */

#if CONFIG_TL_BLE_CTRL_EXT_ADV
	blc_ll_initExtendedAdvertising_module();
	blc_ll_initExtendedAdvSetBuffer(app_advSet_buffer, APP_ADV_SETS_NUMBER);
	blc_ll_initExtAdvDataBuffer(app_advData_buffer, APP_MAX_LENGTH_ADV_DATA);
	blc_ll_initExtScanRspDataBuffer(app_scanRspData_buffer, APP_MAX_LENGTH_SCAN_RESPONSE_DATA);
#endif /* CONFIG_TL_BLE_CTRL_EXT_ADV */

#if CONFIG_TL_BLE_CTRL_PER_ADV
	blc_ll_initPeriodicAdvertising_module();
	blc_ll_initPeriodicAdvParamBuffer(app_perdAdvSet_buffer, APP_PER_ADV_SETS_NUMBER);
	blc_ll_initPeriodicAdvDataBuffer(app_perdAdvData_buffer, APP_MAX_LENGTH_PER_ADV_DATA);
#endif /* CONFIG_TL_BLE_CTRL_PER_ADV */

#if CONFIG_TL_BLE_CTRL_EXT_SCAN
	blc_ll_initExtendedScanning_module();
#endif /* CONFIG_TL_BLE_CTRL_EXT_SCAN */

#if CONFIG_TL_BLE_CTRL_PER_ADV_SYNC
	blc_ll_initPeriodicAdvertisingSynchronization_module();
#endif /* CONFIG_TL_BLE_CTRL_PER_ADV_SYNC */

	blc_ll_setAclConnMaxOctetsNumber(ACL_CONN_MAX_RX_OCTETS, ACL_MASTER_MAX_TX_OCTETS,
					 ACL_SLAVE_MAX_TX_OCTETS);

	/* all ACL connection share same RX FIFO */
	if (blc_ll_initAclConnRxFifo(app_acl_rxfifo, ACL_RX_FIFO_SIZE, ACL_RX_FIFO_NUM) !=
	    BLE_SUCCESS) {
		return INIT_FAILED;
	}

#ifdef CONFIG_BT_CENTRAL
	/* ACL Master TX FIFO */
	if (blc_ll_initAclConnMasterTxFifo(app_acl_mstTxfifo, ACL_MASTER_TX_FIFO_SIZE,
					   ACL_MASTER_TX_FIFO_NUM,
					   CONFIG_TL_BLE_CTRL_MASTER_MAX_NUM) != BLE_SUCCESS) {
		return INIT_FAILED;
	}
#endif /* CONFIG_BT_CENTRAL */

#ifdef CONFIG_BT_PERIPHERAL
	/* ACL Slave TX FIFO */
	if (blc_ll_initAclConnSlaveTxFifo(app_acl_slvTxfifo, ACL_SLAVE_TX_FIFO_SIZE,
					  ACL_SLAVE_TX_FIFO_NUM,
					  CONFIG_TL_BLE_CTRL_SLAVE_MAX_NUM) != BLE_SUCCESS) {
		return INIT_FAILED;
	}
#endif /* CONFIG_BT_PERIPHERAL */

#if CONFIG_SOC_RISCV_TELINK_TL321X || CONFIG_SOC_RISCV_TELINK_TL721X || CONFIG_SOC_RISCV_TELINK_TL322X || CONFIG_SOC_RISCV_TELINK_TL323X || CONFIG_SOC_RISCV_TELINK_TL521X || CONFIG_SOC_RISCV_TELINK_TL523X
	blc_ll_configLegacyAdvEnableStrategy(LEG_ADV_EN_STRATEGY_3);
#endif

	blc_ll_setMaxConnectionNumber(CONFIG_TL_BLE_CTRL_MASTER_MAX_NUM,
				      CONFIG_TL_BLE_CTRL_SLAVE_MAX_NUM);
	blc_ll_setAclMasterConnectionInterval(CONFIG_TL_BLE_CTRL_CONNECTION_INTERVAL_IDX);
	blc_ll_setCreateConnectionTimeout(CONFIG_TL_BLE_CTRL_CONNECTION_TIMEOUT_MS);
	rf_set_power_level(tl_tx_pwr_lt[CONFIG_TL_BLE_CTRL_RF_POWER - TL_TX_POWER_MIN]);

	blc_ll_initChannelSelectionAlgorithm_2_feature();
	blc_ll_init2MPhyCodedPhy_feature();

	/* HCI RX FIFO */
	if (blc_ll_initHciRxFifo(app_hci_rxfifo, HCI_RX_FIFO_SIZE, HCI_RX_FIFO_NUM) !=
	    BLE_SUCCESS) {
		return INIT_FAILED;
	}

	/* HCI TX FIFO */
	if (blc_ll_initHciTxFifo(app_hci_txfifo, HCI_TX_FIFO_SIZE, HCI_TX_FIFO_NUM) !=
	    BLE_SUCCESS) {
		return INIT_FAILED;
	}

	/* HCI RX ACL FIFO */
	if (blc_ll_initHciAclDataFifo(app_hci_rxAclfifo, HCI_RX_ACL_FIFO_SIZE,
				      HCI_RX_ACL_FIFO_NUM) != BLE_SUCCESS) {
		return INIT_FAILED;
	}

	/* HCI Data && Event */
	blc_hci_registerControllerDataHandler(blc_hci_sendACLData2Host);
	blc_hci_registerControllerEventHandler(
		blc_hci_send_data); // controller hci event to host all processed in this func

	/* bluetooth event */
	blc_hci_setEventMask_cmd(HCI_EVT_MASK_DISCONNECTION_COMPLETE);

	/* bluetooth low energy(LE) event, all enable */
	blc_hci_le_setEventMask_cmd(0xFFFFFFFF);
	blc_hci_le_setEventMask_2_cmd(0x7FFFFFFF);

#ifdef CONFIG_BT_CHANNEL_SOUNDING
	app_channel_sounding_init();
#endif

	u8 check_status = blc_controller_check_appBufferInitialization();
	if (check_status != BLE_SUCCESS) {
		return INIT_FAILED;
	}
	/* HCI configuration */
	blc_register_hci_handler(prx, ptx);
#ifdef CONFIG_PM
	/* Enable PM for BLE stack */
	blc_ll_initPowerManagement_module();
	blc_ll_enOsPowerManagement_module();
	/* Enable the sleep masks for BLE stack thread */
	blc_pm_setSleepMask(PM_SLEEP_LEG_ADV | PM_SLEEP_LEG_SCAN | PM_SLEEP_ACL_SLAVE |
			    PM_SLEEP_ACL_MASTER);
	#if CONFIG_SOC_RISCV_TELINK_TL321X || CONFIG_SOC_RISCV_TELINK_TL721X || CONFIG_SOC_RISCV_TELINK_TL322X || CONFIG_SOC_RISCV_TELINK_TL323X || CONFIG_SOC_RISCV_TELINK_TL521X || CONFIG_SOC_RISCV_TELINK_TL523X
	extern void blc_ll_setOsLowPowerExitLatencyUs(uint32_t suspendUs, uint32_t deepretUs);
	blc_ll_setOsLowPowerExitLatencyUs(SUSPEND_EXIT_LATENCY_US, DEEPRETN_EXIT_LATENCY_US);
	#endif
#endif /* CONFIG_PM */

	return INIT_OK;
}

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
#include <zephyr/device.h>
#include <zephyr/net/ieee802154_radio.h>
#include <zephyr/net/ieee802154.h>
#include "ieee802154_tlx.h"
#include "thd_task.h"
#include "debug_gpio.h"

extern void tlx_init_ble_rf_hw(void);
extern void tlx_init_802154_rf_hw(void);
extern void tlx_rf_tx_is_sending(void);
extern void tlx_rf_isr(const void *parameter);
extern bool blc_ll_isOnly802p15p4ScanTaskBusy(void);

extern void openthread_suspend(void);
extern void openthread_resume(void);
extern void net_if_thread_suspend(void);
extern void net_if_thread_resume(void);
extern void net_tc_threads_suspend(void);
extern void net_tc_threads_resume(void);
extern void ot_radio_workq_thread_suspend(void);
extern void ot_radio_workq_thread_resume(void);
#if defined(CONFIG_ZIGBEE_ENABLE)
/* zigbee_radio.c: keep the Zigbee task pump out of BLE-owned time. */
extern void zigbee_pump_suspend(void);
extern void zigbee_pump_resume(void);
#endif
extern volatile bool tlx_rf_zigbee_250K_mode;

volatile bool tlx_rf_802154_mode;
volatile bool tlx_openthread_threads_suspend;
/* Set true after Thread join: 802.15.4 keeps RF permanently, no longer suspends OT threads or hands RF back to BLE */
static volatile bool tlx_802154_permanent_owner;
extern struct k_sem ieee802154_task_ready_sem;

#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
/* Posted whenever the RF becomes (or stays permanently) available to 802.15.4,
 * so the Zigbee task pump can block instead of polling the window state.
 * k_sem_give() is ISR-safe: the mode-change callbacks run in the BLE scheduler.
 */
K_SEM_DEFINE(zigbee_pump_sem, 0, 1);
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */

bool tlx_802154_window_is_open(void)
{
	if (tlx_802154_permanent_owner) {
		return true;
	}

	/* tlx_rf_802154_mode is set/cleared by the BLE scheduler's mode-change
	 * callbacks and stays true for the whole grant. Do not AND it with
	 * tlksdk_thd_checkIsInsertTask1(): that only reflects the scheduler's
	 * current task offset, which changes to the BLE task long before the
	 * slot ends, so the AND is false during most of the window.
	 */
	return tlx_rf_802154_mode;
}

int32_t tlx_802154_window_time_left_us(void)
{
	int32_t left_tick;

	if (tlx_802154_permanent_owner) {
		return 0x7FFFFFFF;
	}

	if (!tlx_rf_802154_mode || !tlksdk_thd_checkIsInsertTask1()) {
		return -1;
	}

	/* Same 24 MHz timebase the post tick was computed from; the signed
	 * difference also covers a post tick that has already expired.
	 */
	left_tick = (int32_t)((tlksdk_thd_getInsertTask1PostTick() | 1) - clock_time());
	if (left_tick <= 0) {
		return 0;
	}

	return left_tick / (int32_t)SYSTEM_TIMER_TICK_1US;
}

/* Suspend OpenThread and 802.15.4 threads at the same time */
_attribute_ram_code_
static void tlx_suspend_openthread_threads(void)
{
	const struct device *const radio_dev =
	DEVICE_DT_GET(DT_CHOSEN(zephyr_ieee802154));

	struct tlx_data *tlx = radio_dev->data;

	if(k_sem_count_get(&tlx->ack_wait) == 0) {
		/* LOG_ERR("ack_wait taking\n"); */
		/* release ack wait semaphore */
		k_sem_give(&tlx->ack_wait);
		/* ack wait failure, disable ack handler */
		tlx->ack_handler_en = false;
	}

	k_sched_lock();
	ot_radio_workq_thread_suspend();
	openthread_suspend();
	net_if_thread_suspend();
	net_tc_threads_suspend();
	k_sched_unlock();
	tlx_openthread_threads_suspend = true;
}

/* Resume OpenThread and 802.15.4 threads at the same time */
_attribute_ram_code_
static void tlx_resume_openthread_threads(void)
{
	k_sched_lock();
	net_if_thread_resume();
	net_tc_threads_resume();
	openthread_resume();
	ot_radio_workq_thread_resume();
	k_sched_unlock();
	tlx_openthread_threads_suspend = false;
}

/* PE0 debug indicator: high = RF owned by BLE, low = 802.15.4/Zigbee window */
#define TLX_RF_MODE_DEBUG_PIN 1

#if TLX_RF_MODE_DEBUG_PIN
#define TLX_RF_MODE_GPIO GPIO_PE0

static inline void tlx_rf_mode_pin_set(int ble)
{
	gpio_write(TLX_RF_MODE_GPIO, ble ? 1 : 0);
}
#endif

_attribute_ram_code_
void tlx_switch_to_802154_mode(void)
{
	// tlx_init_802154_rf_hw();
	if (!tlx_802154_permanent_owner) {
		tlx_resume_openthread_threads();
		k_sem_give(&ieee802154_task_ready_sem);
	}
	tlx_rf_zigbee_250K_mode = false;
	tlx_rf_802154_mode = true;
#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
	k_sem_give(&zigbee_pump_sem);
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */
#if defined(CONFIG_ZIGBEE_ENABLE)
	/* Resume the pump only after the window is marked open. */
	zigbee_pump_resume();
#endif
#if TLX_RF_MODE_DEBUG_PIN
	tlx_rf_mode_pin_set(0);
#endif
}

_attribute_ram_code_
void tlx_switch_to_ble_mode(void)
{
	if (tlx_802154_permanent_owner) {
		/* After join: 802.15.4 keeps RF permanently, no longer suspends OT threads or hands RF back to BLE */
		return;
	}
#if defined(CONFIG_ZIGBEE_ENABLE)
	/* Stop the Zigbee pump before the RF is handed back to BLE: it is not in
	 * tlx_suspend_openthread_threads() and would otherwise keep running
	 * app_proc() - and touch the shared front-end - in BLE time.
	 */
	zigbee_pump_suspend();
#endif
	tlx_rf_tx_is_sending();
	tlx_suspend_openthread_threads();
	k_sem_reset(&ieee802154_task_ready_sem);
	// tlx_rf_zigbee_250K_mode = true;
	tlx_rf_802154_mode = false;
#if TLX_RF_MODE_DEBUG_PIN
	tlx_rf_mode_pin_set(1);
#endif
}

void tlx_switch_to_802154_rf_irq_routine(void)
{
#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
#if CONFIG_DYNAMIC_INTERRUPTS
		/* lock interrupts */
		unsigned int key = irq_lock();
		/* Note: the RF IRQ line (IRQ_ZB_RT) number in Zephyr = physical line + CONFIG_2ND_LVL_ISR_TBL_OFFSET,
		 * consistent with the static binding for BLE in tlx_bt_irq_init() (e.g. 15+12=27 on TL721X) */
		irq_connect_dynamic(IRQ_ZB_RT + CONFIG_2ND_LVL_ISR_TBL_OFFSET, 2,
				(void (*)(const void *))tlx_rf_isr, 0, 0);
		/* unlock interrupts */
		irq_unlock(key);
#else
	#error "error occurred, BLE + 802154 dual-mode need to enable the dynamic interrupts"
#endif
#endif
}

/**
 * @brief   Enable BLE and 802.15.4 coexistence mode
 * @param   None.
 * @return  None.
 */
void tlx_bt_802154_dual_mode_enable(void)
{
	// tlksdk_thd_initFlexibleTask_module();// add by junwei todo
    tlksdk_thd_initInsertTask1_module();
	tlksdk_thd_registerSwitchTo802154RfCb(tlx_init_802154_rf_hw, tlx_init_ble_rf_hw);
	tlksdk_thd_registerModeChangeCb(tlx_switch_to_802154_mode, tlx_switch_to_ble_mode);
	tlksdk_thd_registerRfIsrCb(tlx_rf_isr, NULL);
#if TLX_RF_MODE_DEBUG_PIN
	gpio_function_en(TLX_RF_MODE_GPIO);
	gpio_output_en(TLX_RF_MODE_GPIO);
	gpio_write(TLX_RF_MODE_GPIO, 1);	/* RF starts in BLE mode */
#endif
#ifdef CONFIG_PM
	blc_pm_setSleepMask(PM_SLEEP_LEG_ADV | PM_SLEEP_LEG_SCAN | PM_SLEEP_ACL_SLAVE |
			    PM_SLEEP_ACL_MASTER | PM_SLEEP_THREAD_INSERT_TASK);
#endif
	// // tlksdk_thd_enableFlexibleTask(THD_TASK_ENABLE);
	// tlksdk_thd_enableInsertTask1(THD_TASK_ENABLE);
#if (DEBUG_OT_BLE_GPIO_ENABLE)
	gpio_function_en(GPIO_CHN0);
    gpio_output_en(GPIO_CHN0);
	gpio_function_en(GPIO_CHN1);
    gpio_output_en(GPIO_CHN1);
	gpio_function_en(GPIO_CHN2);
    gpio_output_en(GPIO_CHN2);
	gpio_function_en(GPIO_CHN3);
    gpio_output_en(GPIO_CHN3);
	gpio_function_en(GPIO_CHN4);
    gpio_output_en(GPIO_CHN4);
	gpio_function_en(GPIO_CHN5);
    gpio_output_en(GPIO_CHN5);
	gpio_function_en(GPIO_CHN6);
    gpio_output_en(GPIO_CHN6);
	gpio_function_en(GPIO_CHN7);
    gpio_output_en(GPIO_CHN7);
	gpio_function_en(GPIO_CHN8);
    gpio_output_en(GPIO_CHN8);
	gpio_function_en(GPIO_CHN9);
    gpio_output_en(GPIO_CHN9);
	gpio_function_en(GPIO_CHN10);
    gpio_output_en(GPIO_CHN10);
	// rf_enable_bb_debug();
	// DBG_OT_BLE_CHN0_HIGH;
#endif

}

/**
 * @brief   Disable BLE and 802.15.4 coexistence mode
 * @param   None.
 * @return  None.
 */
void tlx_bt_802154_dual_mode_disable(void)
{
	// tlksdk_thd_enableFlexibleTask(THD_TASK_DISABLE);
    tlksdk_thd_enableInsertTask1(THD_TASK_DISABLE);
	// DBG_OT_BLE_CHN0_LOW;
}

// #ifdef CONFIG_PM
/**
 * @brief   Suspend BLE + 802.15.4 coexistence mode: stops the insert task time slot,
 *          802.15.4 keeps RF permanently and no longer relies on the BLE scheduler.
 *          Restores the RF hardware and IRQ routing, then releases the 802.15.4 threads.
 *          Safe to call after bt_disable(): the RF re-init undoes the controller deinit
 *          radio reset. Must NOT be called while an insert slot is in progress
 *          (park to BLE mode first).
 */
_attribute_no_inline_ void tlx_bt_802154_dual_mode_suspend(void)
{
	tlksdk_thd_enableInsertTask1(THD_TASK_DISABLE);

	tlx_802154_permanent_owner = true;

	tlx_switch_to_802154_rf_irq_routine();
	tlx_init_802154_rf_hw();

	tlx_rf_zigbee_250K_mode = false;
	tlx_rf_802154_mode = true;
#ifdef CONFIG_IEEE802154_TLX_BLE_COEXIST
	/* No further mode-change callback will fire once the insert task is
	 * disabled, so wake the pump explicitly: the window is now permanently
	 * open.
	 */
	k_sem_give(&zigbee_pump_sem);
#endif /* CONFIG_IEEE802154_TLX_BLE_COEXIST */
	k_sem_give(&ieee802154_task_ready_sem);
	tlx_resume_openthread_threads();
#if defined(CONFIG_ZIGBEE_ENABLE)
	/* The pump was suspended by the last window close and no further
	 * mode-change callback will wake it: 802.15.4 owns the RF now.
	 */
	zigbee_pump_resume();
#endif
}

/**
 * @brief   Called to resume BLE + 802.15.4 coexistence after dual_mode_suspend.
 *          Reverts the 802.15.4 permanent ownership and parks the RF back to
 *          BLE mode, so the BLE scheduler can take over the RF again.
 *          Must be called before re-enabling BLE (bt_enable()).
 */
void tlx_bt_802154_dual_mode_resume(void)
{
	/* 1. Revert 802.15.4 permanent ownership so switch_to_ble_mode() resumes time-sharing */
	tlx_802154_permanent_owner = false;

	/* 2. Manually park the RF back to BLE (equivalent to switch_to_ble_mode,
	 *    since there is no BLE scheduler to trigger the switch back after dual_mode_suspend) */
	tlx_rf_tx_is_sending();
	tlx_suspend_openthread_threads();
	k_sem_reset(&ieee802154_task_ready_sem);
	tlx_rf_802154_mode = false;
#if defined(CONFIG_ZIGBEE_ENABLE)
	/* RF is parked back to BLE: stop the Zigbee pump with it. */
	zigbee_pump_suspend();
#endif
}
// #endif

/**
 * @brief   Start BLE and 802.15.4 coexistence mode
 * @param   None.
 * @return  None.
 */
_attribute_no_inline_ void tlx_bt_802154_dual_mode_start(void)
{
    k_sleep(K_SECONDS(1));
    static int insert_flag = 0;
    
    if(insert_flag == 0){
        insert_flag = 1;
        tlksdk_thd_enableInsertTask1(0x01);
    }
}

#endif /* IEEE802154_TLX_BLE_COEXIST */
#endif /* TLK_ONLY_BLE_HOST */
