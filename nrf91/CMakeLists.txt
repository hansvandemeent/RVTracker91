cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(tracker_nrf91)

target_sources(app PRIVATE src/main.c src/status_light.c src/user_button.c src/config_store.c src/armed_state.c
  ../shared/log_timestamp.c
  ../shared/wall_clock.c)
target_sources(app PRIVATE src/webhook/webhook_connection.c src/webhook/webhook_telemetry.c
  src/sensors/environmental.c src/sensors/environmental_change.c src/sensors/accelerometer.c src/gnss.c)
target_include_directories(app PRIVATE include src)
