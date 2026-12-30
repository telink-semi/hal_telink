#
# Copyright (c) 2026, Telink
#
# SPDX-License-Identifier: Apache-2.0
#
# Builds the Telink Zigbee SDK stack and exposes its include directories and
# compile definitions to the application through the "zigbee_sdk" interface
# library.
#

set(ZIGBEE_SDK ${CMAKE_CURRENT_SOURCE_DIR}/../../tl_zigbee_src/zigbee_sdk)

if(NOT EXISTS ${ZIGBEE_SDK}/stack/zigbee)
	message(FATAL_ERROR "Telink Zigbee SDK not found at ${ZIGBEE_SDK}")
endif()

# Interface target inherited by the application (and by the stack library
# below), so both are compiled with the same SDK configuration.
zephyr_interface_library_named(zigbee_sdk)

set(ZIGBEE_SDK_INCLUDE_DIRS
	${CMAKE_CURRENT_SOURCE_DIR}
	${ZIGBEE_SDK}/apps/common
	${ZIGBEE_SDK}/apps/zigbee/sampleCommon
	${ZIGBEE_SDK}/platform
	${ZIGBEE_SDK}/platform/chip_tl721x
	${ZIGBEE_SDK}/platform/riscv
	${ZIGBEE_SDK}/proj
	${ZIGBEE_SDK}/proj/common
	${ZIGBEE_SDK}/proj/drivers
	${ZIGBEE_SDK}/stack/common/includes
	${ZIGBEE_SDK}/stack/hci
	${ZIGBEE_SDK}/stack/ieee802154/mac/includes
	${ZIGBEE_SDK}/stack/ieee802154/phy
	${ZIGBEE_SDK}/stack/zigbee/bdb/includes
	${ZIGBEE_SDK}/stack/zigbee/common/includes
	${ZIGBEE_SDK}/stack/zigbee/gp
	${ZIGBEE_SDK}/stack/zigbee/mac
	${ZIGBEE_SDK}/stack/zigbee/ota
	${ZIGBEE_SDK}/stack/zigbee/ss
	${ZIGBEE_SDK}/stack/zigbee/wwah
	${ZIGBEE_SDK}/stack/zigbee/zb_hci
	${ZIGBEE_SDK}/stack/zigbee/zbapi
	${ZIGBEE_SDK}/stack/zigbee/zcl
)

set(ZIGBEE_SDK_DEFINES
	ZB_STACK_USED=1
	BLC_ZEPHYR_BLE_INTEGRATION=1
	# Marks SDK translation units built inside the Zephyr OSIF port; SDK
	# sources use it to yield symbols the hal_telink module already provides.
	TL_ZEPHYR_OSIF=1
)

if(CONFIG_SOC_RISCV_TELINK_TL721X)
	list(APPEND ZIGBEE_SDK_DEFINES MCU_CORE_TL721X=1)
	list(APPEND ZIGBEE_SDK_INCLUDE_DIRS
		${ZIGBEE_SDK}/platform/chip_tl721x/lib/include
	)
endif()

if(CONFIG_ZIGBEE_DUAL_MODE_WITH_MATTER)
	list(APPEND ZIGBEE_SDK_DEFINES DUAL_MODE_WITH_MATTER=1)
endif()

target_include_directories(zigbee_sdk INTERFACE ${ZIGBEE_SDK_INCLUDE_DIRS})
target_compile_definitions(zigbee_sdk INTERFACE ${ZIGBEE_SDK_DEFINES})

zephyr_library()

# proj/tl_common.h includes "app_cfg.h", which is owned by the application
# (the application provides it under its include/ directory).
zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)

# Put the Zigbee SDK include directories first: the HAL module adds the BLE SDK
# include directories globally, and both SDKs ship same-named headers (e.g.
# tl_common.h). The stack sources must see the Zigbee ones.
target_include_directories(${ZEPHYR_CURRENT_LIBRARY} BEFORE PRIVATE
	${ZIGBEE_SDK_INCLUDE_DIRS}
)

target_link_libraries(${ZEPHYR_CURRENT_LIBRARY} PRIVATE zigbee_sdk)
zephyr_library_link_libraries(m)

# Vendor code is not written against Zephyr's warning policy.
zephyr_library_compile_options(
	-Wno-unused-parameter
	-Wno-unused-variable
	-Wno-unused-function
	-Wno-sign-compare
)

# Portable SDK layers. The vendor startup/linker files and the SDK's own
# main() are intentionally not compiled: Zephyr owns boot and main().
file(GLOB_RECURSE ZIGBEE_SDK_SOURCES
	${ZIGBEE_SDK}/proj/*.c
	${ZIGBEE_SDK}/stack/common/*.c
	${ZIGBEE_SDK}/stack/ieee802154/*.c
	${ZIGBEE_SDK}/stack/zigbee/*.c
	${ZIGBEE_SDK}/apps/zigbee/sampleCommon/*.c
)

# --- OSIF boundary: exactly one provider per platform symbol -------------------
#
# stack/ieee802154/utils/ implements the standalone (non-Zigbee) 802.15.4 MAC
# variant: its config/hook objects (g_mac_params, beacon hooks, task/queue
# tables, ...) duplicate the Zigbee-variant providers in stack/zigbee/
# (zb_config.c, mac_hook.c). The vendor Zigbee projects do not compile this
# directory; compiling it here let the standalone variant win the link and
# replace the Zigbee PIB/beacon behaviour. Keep the vendor split.
list(FILTER ZIGBEE_SDK_SOURCES EXCLUDE REGEX ".*/stack/ieee802154/utils/.*")

# proj/common/swap.c duplicates the byte-order helpers that hal_telink already
# compiles with identical signatures; use the single HAL copy. utility.c stays
# in the build: its xcrc32 (needed by drv_nv.c) has no HAL counterpart, while
# its duplicate hex_to_str is #ifdef'ed out under TL_ZEPHYR_OSIF.
list(FILTER ZIGBEE_SDK_SOURCES EXCLUDE REGEX ".*/proj/common/swap\\.c$")

zephyr_library_sources(
	zigbee_init.c
	zigbee_radio.c
	${ZIGBEE_SDK_SOURCES}
)
