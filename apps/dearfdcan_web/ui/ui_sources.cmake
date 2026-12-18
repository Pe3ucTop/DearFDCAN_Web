# The windows of the page, one file each (included by apps/dearfdcan_web/CMakeLists.txt and tests/CMakeLists.txt; APP_DIR is set by them)
set(DEARFDCAN_UI_SOURCES
    ${APP_DIR}/ui/ui_common.cpp
    ${APP_DIR}/ui/frame_table.cpp
    ${APP_DIR}/ui/devices_window.cpp
    ${APP_DIR}/ui/gpio_pins.cpp
    ${APP_DIR}/ui/rx_trace_window.cpp
    ${APP_DIR}/ui/rx_stats_window.cpp
    ${APP_DIR}/ui/tx_history_window.cpp
    ${APP_DIR}/ui/tx_composer_window.cpp
    ${APP_DIR}/ui/log_window.cpp
    ${APP_DIR}/ui/benchmark_window.cpp)
