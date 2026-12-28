# 内嵌预渲染帧（RLE）、帧清单、帧解码与 DASHBOARD 字形 atlas
idf_component_register(
    SRCS
        "assets.cpp"
        "frame_store.cpp"
        "glyph_font.cpp"
    INCLUDE_DIRS "include"
    REQUIRES sticky_hal
    EMBED_FILES
        "lightday.rle"
        "ui.rle"
        "dashboard_glyphs.bin"
)
