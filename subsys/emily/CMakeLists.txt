# Copyright (c) 2026
# SPDX-License-Identifier: Apache-2.0

zephyr_library()

zephyr_library_link_libraries_ifdef(CONFIG_FAT_FILESYSTEM_ELM ELMFAT)

zephyr_library_sources_ifdef(CONFIG_EMILY_AUDIO audio.c)
zephyr_library_sources_ifdef(CONFIG_EMILY_CAMERA camera.c)
zephyr_library_sources_ifdef(CONFIG_EMILY_STORAGE storage.c)
zephyr_library_sources_ifdef(CONFIG_EMILY_UI ui.c)
