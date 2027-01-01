cmake_minimum_required(VERSION 3.22)

# reTerminal Sticky: ESP32-S3 (8MB Octal PSRAM / 32MB Flash / 3.97" 电子纸)
# 固定 target: 不固定时 CMake 会退回默认 esp32, PSRAM/外设等报错
set(IDF_TARGET "esp32s3" CACHE STRING "Target chip")

# 板级驱动组件: 提取自 OSHW-reTerminal-Sticky
# (seeed_epaper / gt911 / pcf8563 / bq27220 / button / debug_logging / sticky_hal)
# 来源、许可与同步方法见 components/README.md
# 自研应用组件: inkstick 业务模块（core / clock / portal / wifi / assets / ui / sound / app）
# 与 vendored 驱动分目录存放，说明见 modules/README.md
list(APPEND EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/components"
    "${CMAKE_CURRENT_LIST_DIR}/modules"
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(inkstick)

# 守卫: 电子纸双帧缓冲 (~2 x 96KB) 分配在 PSRAM capabilities heap,
# 要求启动即初始化的 Octal PSRAM 且对 malloc 可用 (官方技能文档建议的检查)
if(NOT CONFIG_SPIRAM OR NOT CONFIG_SPIRAM_MODE_OCT OR NOT CONFIG_SPIRAM_BOOT_INIT
   OR NOT (CONFIG_SPIRAM_USE_MALLOC OR CONFIG_SPIRAM_USE_CAPS_ALLOC))
    message(FATAL_ERROR "Sticky display requires boot-initialized octal PSRAM in the capabilities heap")
endif()

# The assets partition image is part of merge-bin's flash_args; make direct
# ninja invocations of merge-bin build it first too (idf.py merge-bin already
# runs the default build).
if(TARGET merge-bin AND TARGET assets_image)
    add_dependencies(merge-bin assets_image)
endif()
