# XIAO ESP32S3 Sense Zephyr Workspace

This repository is the out-of-tree Zephyr module and manifest repository for
the Seeed XIAO ESP32S3 Sense development board setup.

It currently provides:

- `xiao_esp32s3_sense/esp32s3/procpu`, an out-of-tree board definition based on
  Zephyr's upstream `xiao_esp32s3/esp32s3/procpu/sense` support.
- `xiao_esp32s3_sense_expansion_board`, a project-local shield for the Seeed
  XIAO Expansion Board.
- Board and DTS roots through `zephyr/module.yml`, so west can discover this
  module's boards and shields.

## Workspace

The workspace directory is named `zephyr-workspace`.

```sh
cd zephyr-workspace
west update
west packages pip --install
```

## Build

Add the Python environment that contains `west` and ESP32 tooling such as
`esptool` to `PATH` before building. For example:

```sh
export PATH="$HOME/zephyrproject/.venv/bin:$PATH"
```

Build a basic sample for the XIAO ESP32S3 Sense board:

```sh
west build -b xiao_esp32s3_sense/esp32s3/procpu zephyr/samples/hello_world
```

Build with the project-local expansion board shield:

```sh
west build -b xiao_esp32s3_sense/esp32s3/procpu --shield xiao_esp32s3_sense_expansion_board zephyr/samples/hello_world
```

The Sense board's on-board microSD socket uses D2/GPIO3 for SPI CS. The generic
XIAO expansion board microSD socket also uses D2, so this project-local shield
keeps the on-board socket enabled and leaves the expansion board socket disabled
unless the hardware is modified to provide a separate chip-select line.

## Camera

The connected Emily prototype camera module is OV3660. The board devicetree
describes the sensor as `ovti,ov3660`, but the local Zephyr tree does not yet
include an OV3660 video sensor driver. Until that driver is added, the camera
path is intentionally disabled instead of probing it as the upstream OV2640
Sense variant.

## Bluetooth LE

Fetch the Espressif binary HAL blobs once per workspace before building BLE
applications:

```sh
west blobs fetch hal_espressif
```

Build the local BLE validation sample:

```sh
west build -p always -b xiao_esp32s3_sense/esp32s3/procpu emily_kit/samples/07_ble_beacon
```

The board DTS enables the ESP32-S3 HCI controller node and selects it as
`zephyr,bt-hci`, so BLE applications can enable Zephyr Bluetooth from their own
`prj.conf` with `CONFIG_BT=y` and the required host roles/services.
