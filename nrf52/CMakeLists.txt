#
# Copyright (c) 2024 Nordic Semiconductor ASA
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(companion)

target_sources(app PRIVATE src/main.c)
target_sources(app PRIVATE ../shared/log_timestamp.c
  ../shared/wall_clock.c)
target_sources(app PRIVATE src/nrf91_log_backend.c)
target_sources(app PRIVATE src/nrf91_log_usb.c)
target_sources(app PRIVATE src/usb_console.c)
target_sources(app PRIVATE src/config_cmd.c)
target_sources(app PRIVATE src/sensitivity.c)
target_sources(app PRIVATE src/force_arm.c)
target_sources(app PRIVATE src/log_store.c)
target_sources_ifdef(CONFIG_BT app PRIVATE src/ble.c)
target_sources_ifdef(CONFIG_BT app PRIVATE src/ble_log.c)
