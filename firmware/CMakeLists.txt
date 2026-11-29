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
