# Copyright (c) 2026
# SPDX-License-Identifier: Apache-2.0
#
# This CMake file is picked by the Zephyr build system because it is defined
# as the module CMake entry point (see zephyr/module.yml).

zephyr_include_directories(include)

if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/subsys/CMakeLists.txt)
  add_subdirectory(subsys)
endif()

if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/drivers/CMakeLists.txt)
  add_subdirectory(drivers)
endif()
