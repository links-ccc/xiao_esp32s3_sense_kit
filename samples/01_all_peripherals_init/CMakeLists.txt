cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(emily_all_peripherals_init)

target_sources(app PRIVATE
  src/main.c
  ../common/emily_sample_common.c
  ../common/emily_audio.c
  ../common/emily_camera.c
)
target_include_directories(app PRIVATE ../common)
