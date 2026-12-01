# PC simulator: the firmware UI (components/ui) and departure logic (components/transit)
# in an SDL2 window on Windows. Build with sim/build.ps1, see firmware/README.md "Simulator".
#
# Needs a MinGW-w64 gcc (ui.c uses GCC asm labels for the embedded fonts, which MSVC lacks).
# Downloads (pinned, hash-checked, only if not present):
#   - SDL2 2.32.10 MinGW development package (github.com/libsdl-org/SDL), linked statically
#   - LVGL 9.5.0, only if firmware/managed_components/lvgl__lvgl is missing (idf.py fetches it)
#   - cJSON 1.7.18, only if no ESP-IDF tree is found (IDF_PATH or C:/esp/v5.5.x/esp-idf)
cmake_minimum_required(VERSION 3.20)
project(esp_intercom_sim C ASM)

if(NOT MINGW)
    message(FATAL_ERROR "The simulator needs a MinGW-w64 gcc (e.g. C:/Strawberry/c/bin/gcc.exe "
                        "or MSYS2 mingw64); use sim/build.ps1, which picks one.")
endif()

include(FetchContent)
set(FW ${CMAKE_CURRENT_LIST_DIR}/..)
set(SIM ${CMAKE_CURRENT_LIST_DIR})

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# ---------------------------------------------------------------------------
# Third-party sources
# ---------------------------------------------------------------------------

FetchContent_Declare(sdl2
    URL https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.tar.gz
    URL_HASH SHA256=83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(sdl2)
set(SDL2_ROOT ${sdl2_SOURCE_DIR}/x86_64-w64-mingw32)
find_package(SDL2 REQUIRED CONFIG PATHS ${SDL2_ROOT}/lib/cmake/SDL2 NO_DEFAULT_PATH)

# LVGL: the same 9.5.0 the board build uses (managed_components is filled by idf.py).
set(LVGL_DIR "${FW}/managed_components/lvgl__lvgl" CACHE PATH "LVGL 9.5.0 source tree")
if(NOT EXISTS "${LVGL_DIR}/lvgl.h")
    FetchContent_Declare(lvgl
        URL https://github.com/lvgl/lvgl/archive/refs/tags/v9.5.0.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(lvgl)
    if(NOT lvgl_POPULATED)
        FetchContent_Populate(lvgl)
    endif()
    set(LVGL_DIR ${lvgl_SOURCE_DIR})
endif()
message(STATUS "LVGL: ${LVGL_DIR}")

# cJSON: the copy inside ESP-IDF (as test/run_tests.sh uses), else a pinned download.
set(CJSON_DIR "" CACHE PATH "Directory with cJSON.c / cJSON.h")
if(NOT CJSON_DIR)
    foreach(idf "$ENV{IDF_PATH}" "C:/esp/v5.5.5/esp-idf" "C:/esp/v5.5.2/esp-idf")
        if(idf AND EXISTS "${idf}/components/json/cJSON/cJSON.c")
            set(CJSON_DIR "${idf}/components/json/cJSON")
            break()
        endif()
    endforeach()
endif()
if(NOT CJSON_DIR)
    FetchContent_Declare(cjson
        URL https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.18.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(cjson)
    if(NOT cjson_POPULATED)
        FetchContent_Populate(cjson)
    endif()
    set(CJSON_DIR ${cjson_SOURCE_DIR})
endif()
message(STATUS "cJSON: ${CJSON_DIR}")

# ---------------------------------------------------------------------------
# Settings taken from the firmware's Kconfig defaults (single source of truth)
# ---------------------------------------------------------------------------

file(READ ${FW}/components/transit/Kconfig TRANSIT_KCONFIG)
string(REGEX MATCH "config TRANSIT_OEBB_AID[^\n]*\n[^\n]*\n[ \t]*default \"([^\"]*)\"" _ "${TRANSIT_KCONFIG}")
set(OEBB_AID "${CMAKE_MATCH_1}")
file(READ ${FW}/components/fermax_io/Kconfig FERMAX_KCONFIG)
string(REGEX MATCH "config FERMAX_DOOR_PULSE_DEFAULT_MS[^\n]*\n[^\n]*\n[ \t]*default ([0-9]+)" _ "${FERMAX_KCONFIG}")
set(DOOR_PULSE_MS "${CMAKE_MATCH_1}")
if(NOT OEBB_AID OR NOT DOOR_PULSE_MS)
    message(FATAL_ERROR "Could not read the Kconfig defaults (TRANSIT_OEBB_AID, FERMAX_DOOR_PULSE_DEFAULT_MS)")
endif()

find_package(Git QUIET)
set(SIM_VERSION "unknown")
if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --always --dirty
                    WORKING_DIRECTORY ${FW} OUTPUT_VARIABLE SIM_VERSION
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()

# ---------------------------------------------------------------------------
# LVGL with the SDL2 driver (sim/lv_conf.h mirrors the firmware's sdkconfig)
# ---------------------------------------------------------------------------

file(GLOB_RECURSE LVGL_SRCS CONFIGURE_DEPENDS ${LVGL_DIR}/src/*.c)
add_library(lvgl STATIC ${LVGL_SRCS})
target_include_directories(lvgl PUBLIC ${LVGL_DIR} ${SIM} ${SDL2_ROOT}/include)
target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE SDL_MAIN_HANDLED)
target_compile_options(lvgl PRIVATE -w)
target_link_libraries(lvgl PUBLIC SDL2::SDL2-static)

# ---------------------------------------------------------------------------
# Firmware sources + ESP-IDF / board shims
# ---------------------------------------------------------------------------

set(FW_INCLUDES
    ${SIM}/shim/include
    ${FW}/components/ui
    ${FW}/components/ui/include
    ${FW}/components/transit/include
    ${FW}/components/net/include
    ${FW}/components/ota/include
    ${FW}/components/ha_mqtt/include
    ${FW}/components/fermax_io/include
    ${FW}/components/ambient/include
    ${CJSON_DIR})
set(FW_DEFS
    "CONFIG_TRANSIT_OEBB_MGATE=1"
    "CONFIG_TRANSIT_OEBB_AID=\"${OEBB_AID}\""
    "CONFIG_FERMAX_DOOR_PULSE_DEFAULT_MS=${DOOR_PULSE_MS}"
    "SIM_VERSION=\"${SIM_VERSION}\"")
set(FW_OPTS -include ${SIM}/shim/include/sim_compat.h -Wall -Wno-unused-parameter -Wno-unused-function -Wno-format-truncation)

# Embedded fonts: the same symbols as idf_component_register(EMBED_FILES ...) produces.
set(FONT_MONTSERRAT ${FW}/components/ui/fonts/Montserrat-Medium.ttf)
set(FONT_MDI ${FW}/components/ui/fonts/materialdesignicons-webfont.ttf)
configure_file(${SIM}/fonts.S.in ${CMAKE_CURRENT_BINARY_DIR}/fonts.S @ONLY)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/fonts.S PROPERTIES
    OBJECT_DEPENDS "${FONT_MONTSERRAT};${FONT_MDI}")

# transit_fetch.c twice: as on the board, and with CONFIG_TRANSIT_MOCK_DISRUPTIONS (--mock
# picks it at run time). The parser calls go through shim/transit_sim.c, which can shift the
# times of fixture responses to "now".
set(PARSE_RENAMES
    "wl_parse_monitor=sim_wl_parse_monitor"
    "wl_parse_efa_dm=sim_wl_parse_efa_dm"
    "oebb_parse_stboard=sim_oebb_parse_stboard"
    "oebb_parse_mgate=sim_oebb_parse_mgate")
foreach(variant real mock)
    add_library(transit_fetch_${variant} OBJECT ${FW}/components/transit/src/transit_fetch.c)
    target_include_directories(transit_fetch_${variant} PRIVATE ${FW_INCLUDES})
    target_compile_options(transit_fetch_${variant} PRIVATE ${FW_OPTS})
    target_compile_definitions(transit_fetch_${variant} PRIVATE ${FW_DEFS} ${PARSE_RENAMES}
        "transit_start=transit_start_${variant}"
        "transit_snapshot=transit_snapshot_${variant}")
endforeach()
target_compile_definitions(transit_fetch_mock PRIVATE CONFIG_TRANSIT_MOCK_DISRUPTIONS=1)

add_executable(esp_intercom_sim
    ${SIM}/sim_main.c
    ${SIM}/shim/esp_shim.c
    ${SIM}/shim/freertos_shim.c
    ${SIM}/shim/nvs_shim.c
    ${SIM}/shim/http_shim.c
    ${SIM}/shim/board_shim.c
    ${SIM}/shim/transit_sim.c
    ${CMAKE_CURRENT_BINARY_DIR}/fonts.S
    $<TARGET_OBJECTS:transit_fetch_real>
    $<TARGET_OBJECTS:transit_fetch_mock>
    ${FW}/components/ui/ui.c
    ${FW}/components/ui/ui_settings.c
    ${FW}/components/ui/mdi_icons.c
    ${FW}/components/ui/img_sbahn_80.c
    ${FW}/components/ui/img_airplane_22.c
    ${FW}/components/ui/img_door_64.c
    ${FW}/components/ui/img_cityjet_desiro.c
    ${FW}/components/ui/img_cityjet_doppelstock.c
    ${FW}/components/ui/img_wien_type_u.c
    ${FW}/components/ui/img_wien_type_x.c
    ${FW}/components/ui/img_u1_text.c
    ${FW}/components/ui/img_u2_text.c
    ${FW}/components/ui/img_o_text.c
    ${FW}/components/ui/img_oebb_logo.c
    ${FW}/components/ui/img_wl_logo.c
    ${FW}/components/transit/src/board.c
    ${FW}/components/transit/src/board_config.c
    ${FW}/components/transit/src/transit_parse.c
    ${FW}/components/transit/src/vienna_time.c
    ${FW}/components/ambient/src/ambient_calc.c
    ${CJSON_DIR}/cJSON.c)
target_include_directories(esp_intercom_sim PRIVATE ${FW_INCLUDES})
target_compile_definitions(esp_intercom_sim PRIVATE ${FW_DEFS}
    "SIM_DEFAULT_FIXTURES=\"${FW}/test/fixtures\"")
target_compile_options(esp_intercom_sim PRIVATE $<$<COMPILE_LANGUAGE:C>:${FW_OPTS}>)
target_link_libraries(esp_intercom_sim PRIVATE lvgl winhttp winmm m)
# One self-contained .exe: no SDL2.dll or MinGW runtime DLLs needed next to it.
target_link_options(esp_intercom_sim PRIVATE -static)
