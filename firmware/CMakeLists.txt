cmake_minimum_required(VERSION 3.16)

# ESP32-P4 silicon profile. Waveshare ships rev3.x by default; boards with
# rev1.x silicon need: idf.py -DP4_SILICON=rev1_3 -B build-rev1_3 build
if(NOT DEFINED P4_SILICON)
    set(P4_SILICON rev3_x)
endif()
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.defaults.${P4_SILICON}")

# Firmware version: the release tag in CI (FW_VERSION=v1.2.3), otherwise `git describe`.
# The OTA updater compares it with the latest GitHub release.
if(DEFINED ENV{FW_VERSION} AND NOT "$ENV{FW_VERSION}" STREQUAL "")
    set(PROJECT_VER "$ENV{FW_VERSION}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_intercom)

# Release builds (FW_VERSION set, as in CI) must never contain test mocks: they would reach
# every board via OTA. Local builds keep whatever the git-ignored sdkconfig says.
if(DEFINED ENV{FW_VERSION} AND NOT "$ENV{FW_VERSION}" STREQUAL "" AND CONFIG_TRANSIT_MOCK_DISRUPTIONS)
    message(FATAL_ERROR "Release build $ENV{FW_VERSION} with CONFIG_TRANSIT_MOCK_DISRUPTIONS=y: "
                        "switch the mock off (menuconfig -> Departures (ÖBB)) or unset FW_VERSION.")
endif()
