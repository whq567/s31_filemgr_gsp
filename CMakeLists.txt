# For more information about build system see
# https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/build-system.html
# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3-idf5_co5300-qspi_lvgl8)

# LVGL 8 passes the IME subclass instead of its lv_obj_t to set_mode.
# Fix only the build copy, leaving the managed dependency untouched.
if(CONFIG_LV_USE_IME_PINYIN)
    idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
    set(ime_dir "${lvgl_dir}/src/extra/others/ime")
    set(ime_src "${ime_dir}/lv_ime_pinyin.c")
    file(READ "${ime_src}" ime_code)
    if(ime_code MATCHES "lv_ime_pinyin_set_mode[(]pinyin_ime,")
        string(REPLACE "lv_ime_pinyin_set_mode(pinyin_ime," "lv_ime_pinyin_set_mode(obj," ime_code "${ime_code}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ime_src}")
        set_source_files_properties("${ime_src}" TARGET_DIRECTORY ${lvgl_lib} PROPERTIES HEADER_FILE_ONLY TRUE)
        file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/reader_ime.c" CONTENT "${ime_code}" @ONLY)
        target_sources(${lvgl_lib} PRIVATE "${CMAKE_BINARY_DIR}/reader_ime.c")
        set_source_files_properties("${CMAKE_BINARY_DIR}/reader_ime.c" TARGET_DIRECTORY ${lvgl_lib}
                                    PROPERTIES INCLUDE_DIRECTORIES "${ime_dir}")
    endif()
endif()
