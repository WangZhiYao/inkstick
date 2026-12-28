# 界面音效与 SOUND 开关（NVS 持久化）
idf_component_register(
    SRCS "sound.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        nvs_flash
        sticky_hal
)
