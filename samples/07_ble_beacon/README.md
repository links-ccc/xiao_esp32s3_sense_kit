# BLE Beacon Sample

Minimal Bluetooth LE validation sample for the Seeed XIAO ESP32S3 Sense board.

The application enables Zephyr Bluetooth, starts connectable advertising, and
advertises as `XIAO S3 BLE`.

## Build

Fetch Espressif binary blobs once per workspace:

```sh
west blobs fetch hal_espressif
```

Build the sample:

```sh
west build -p always -b xiao_esp32s3_sense/esp32s3/procpu emily_kit/samples/07_ble_beacon
```

The board devicetree already selects the ESP32-S3 HCI node through
`zephyr,bt-hci = &esp32_bt_hci`, so application BLE work normally starts from
`CONFIG_BT=y` plus the required host roles and services in `prj.conf`.
