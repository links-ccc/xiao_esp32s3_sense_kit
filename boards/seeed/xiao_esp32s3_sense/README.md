# Seeed XIAO ESP32S3 Sense

This out-of-tree board mirrors Zephyr's upstream `xiao_esp32s3/esp32s3/procpu/sense`
support while keeping project-specific board work in this module.

Build a basic sample with:

```sh
west build -b xiao_esp32s3_sense/esp32s3/procpu zephyr/samples/hello_world
```

Use the project-local expansion board shield with:

```sh
west build -b xiao_esp32s3_sense/esp32s3/procpu --shield xiao_esp32s3_sense_expansion_board zephyr/samples/hello_world
```
