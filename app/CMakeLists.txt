# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(emily_badge_v2)

target_include_directories(app PRIVATE include)

target_sources(app PRIVATE
  src/main.c
  src/badge_store.c
  src/capture.c
  src/http_server.c
  src/wifi.c
)
