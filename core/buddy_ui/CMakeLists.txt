file(GLOB custom_fonts "${CMAKE_CURRENT_LIST_DIR}/fonts/custom/*.c")
idf_component_register(SRCS "buddy_ui.c" "bui_glow.c" "icons/bui_glyphs.c" ${custom_fonts}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "fonts"
                       REQUIRES lvgl__lvgl heap)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE=1)
endif()
