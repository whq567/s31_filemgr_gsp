cmake_minimum_required(VERSION 3.16)
project(theme_test C)
enable_testing()
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LV "${ROOT}/managed_components/lvgl__lvgl")
file(GLOB_RECURSE LV_SOURCES "${LV}/src/*.c")
add_executable(theme_test theme_v6.c ${ROOT}/main/theme_ui.c ${ROOT}/main/cjk_font_24.c ${ROOT}/main/symbol_font_24.c ${LV_SOURCES})
target_sources(theme_test PRIVATE ${ROOT}/main/dial_math.c ${ROOT}/main/dial_face.c ${ROOT}/main/desk_clock.c)
target_sources(theme_test PRIVATE ${ROOT}/main/app_resource.c ${ROOT}/main/prompt_store.c ${ROOT}/main/sensor_ui.c)
set_source_files_properties(${ROOT}/main/app_resource.c PROPERTIES COMPILE_DEFINITIONS "RESOURCE_ROOT=\".\"")
target_include_directories(theme_test PRIVATE host ${ROOT}/main ${ROOT}/build ${LV})
target_compile_definitions(theme_test PRIVATE HOST_LVGL LV_CONF_SKIP LV_KCONFIG_IGNORE LV_USE_USER_DATA=1 LV_COLOR_16_SWAP=1 LV_MEM_CUSTOM=1 LV_FONT_FMT_TXT_LARGE=1 LV_USE_LARGE_COORD=1 LV_USE_PNG=1 LV_FONT_MONTSERRAT_16=1)

add_executable(media_test media_test.c ${LV_SOURCES})
target_include_directories(media_test PRIVATE host ${ROOT}/main ${LV})
target_compile_definitions(media_test PRIVATE LV_CONF_SKIP LV_KCONFIG_IGNORE LV_USE_USER_DATA=1 LV_USE_LARGE_COORD=1 LV_MEM_CUSTOM=1)

add_executable(app_router_test app_router_test.c ${ROOT}/main/app_router.c)
add_executable(apps_test apps_test.c ${ROOT}/main/app_router.c ${ROOT}/main/apps.c)
add_executable(resource_test resource_test.c ${ROOT}/main/app_resource.c ${ROOT}/main/prompt_store.c)
add_executable(shake_test shake_test.c ${ROOT}/main/shake.c)
add_executable(sensor_test sensor_test.c)
add_executable(appcfg_snapshot_test appcfg_snapshot_test.c)
target_include_directories(appcfg_snapshot_test PRIVATE host appcfg_host)
add_executable(dial_math_test dial_math_test.c ${ROOT}/main/dial_math.c)
add_executable(power_policy_test power_policy_test.c)
add_executable(rf_policy_test rf_policy_test.c)
foreach(t app_router_test apps_test resource_test shake_test sensor_test appcfg_snapshot_test dial_math_test power_policy_test rf_policy_test)
    target_include_directories(${t} PRIVATE ${ROOT}/main)
    target_compile_options(${t} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    add_test(NAME ${t} COMMAND ${t} WORKING_DIRECTORY ${ROOT})
endforeach()

# MinGW installations carry zlib inside their target sysroot; CMake's FindZLIB
# does not automatically search that directory, so seed the hints from the C
# compiler location before falling back to a normal system lookup.
get_filename_component(_zlib_cc_dir "${CMAKE_C_COMPILER}" DIRECTORY)
get_filename_component(_zlib_root "${_zlib_cc_dir}" DIRECTORY)
find_path(ZLIB_INCLUDE_DIR NAMES zlib.h
          HINTS "${_zlib_root}/x86_64-w64-mingw32/include" "${_zlib_root}/include")
find_library(ZLIB_LIBRARY NAMES z
             HINTS "${_zlib_root}/x86_64-w64-mingw32/lib" "${_zlib_root}/lib")
find_package(ZLIB REQUIRED)
add_executable(book_core_test book_core_test.c ${ROOT}/main/book_core.c)
target_include_directories(book_core_test PRIVATE ${ROOT}/main)
target_compile_definitions(book_core_test PRIVATE BOOK_HOST_TEST)
target_compile_options(book_core_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
target_link_libraries(book_core_test PRIVATE ZLIB::ZLIB)
add_test(NAME book_core_test COMMAND book_core_test WORKING_DIRECTORY ${ROOT})

add_executable(books_ui_test books_ui_test.c)
add_executable(transfer_test transfer_test.c)
target_include_directories(transfer_test PRIVATE ${ROOT}/main)
target_compile_options(transfer_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME transfer_test COMMAND transfer_test)
target_include_directories(books_ui_test PRIVATE ${ROOT}/main)
target_compile_options(books_ui_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME books_ui_test COMMAND books_ui_test WORKING_DIRECTORY ${ROOT})

add_executable(symbol_font_test symbol_font_test.c ${ROOT}/main/symbol_font_24.c
               ${ROOT}/main/cjk_font_24.c ${LV_SOURCES})
target_include_directories(symbol_font_test PRIVATE host ${ROOT}/main ${ROOT}/build ${LV})
target_compile_definitions(symbol_font_test PRIVATE LV_CONF_SKIP LV_KCONFIG_IGNORE
                           LV_USE_USER_DATA=1 LV_COLOR_16_SWAP=1 LV_MEM_CUSTOM=1
                           LV_FONT_FMT_TXT_LARGE=1 LV_USE_LARGE_COORD=1 LV_USE_PNG=1
                           LV_FONT_MONTSERRAT_16=1)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/symbol_font_test.c
                            PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-UNDEBUG")
add_test(NAME symbol_font_test COMMAND symbol_font_test WORKING_DIRECTORY ${ROOT})
