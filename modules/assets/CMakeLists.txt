# 预渲染帧（RLE）与 DASHBOARD 字形 atlas：打包进 assets 分区，运行时 mmap
idf_component_register(
    SRCS
        "assets.cpp"
        "assets_image.cpp"
        "esp_assets_partition.cpp"
        "frame_store.cpp"
        "glyph_font.cpp"
    INCLUDE_DIRS "include"
    REQUIRES sticky_hal
    PRIV_REQUIRES esp_partition
)

idf_build_get_property(python PYTHON)
idf_build_get_property(project_dir PROJECT_DIR)
idf_build_get_property(build_dir BUILD_DIR)

set(assets_image "${build_dir}/assets.bin")
set(assets_packer "${project_dir}/tools/pack_assets.py")
partition_table_get_partition_info(assets_partition_size "--partition-name assets" "size")
if(NOT assets_partition_size)
    message(FATAL_ERROR "partitions.csv has no 'assets' partition")
endif()

add_custom_command(
    OUTPUT "${assets_image}"
    COMMAND "${python}" "${assets_packer}"
        --output "${assets_image}"
        --max-size "${assets_partition_size}"
        --deck "${CMAKE_CURRENT_SOURCE_DIR}/lightday.rle"
        --ui "${CMAKE_CURRENT_SOURCE_DIR}/ui.rle"
        --glyphs "${CMAKE_CURRENT_SOURCE_DIR}/dashboard_glyphs.bin"
    DEPENDS
        "${assets_packer}"
        "${CMAKE_CURRENT_SOURCE_DIR}/lightday.rle"
        "${CMAKE_CURRENT_SOURCE_DIR}/ui.rle"
        "${CMAKE_CURRENT_SOURCE_DIR}/dashboard_glyphs.bin"
    COMMENT "Packing assets partition image (lightday.rle + ui.rle + dashboard_glyphs.bin)"
    VERBATIM
)
add_custom_target(assets_image ALL DEPENDS "${assets_image}")

# Adds `idf.py assets-flash` and includes the image in `idf.py flash` (and in
# flash_args / flasher_args.json used by merge-bin and external flashing tools).
esp_partition_register_target(assets "${assets_image}"
    ALWAYS_PLAINTEXT
    DEPENDS assets_image
    FLASH_IN_PROJECT
)
