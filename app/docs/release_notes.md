# Emily Badge V1.0 Release Notes

## Added

- Zephyr app entry under `app/`.
- SD-backed event store with append-only `manifest.jsonl` and `ack.jsonl`.
- Photo capture route with OV3660 RGB565 raw configuration at 800x600.
- WAV recording route with periodic SD sync and final header repair on stop.
- SoftAP HTTP server with embedded browser UI.
- JSON API for status, events, file streaming, capture, recording, and ack.
- PC sync client that downloads pending files, validates byte count, hashes local
  files, and sends ack.
- Automated HTTP acceptance script for V1.0 validation.

## Build Result

The app builds for:

```text
xiao_esp32s3_sense/esp32s3/procpu + xiao_esp32s3_sense_expansion_board
```

Observed build size from the local build:

```text
FLASH: 735124 B / 8388352 B
dram0_0_seg: 365168 B / 399108 B
ext_dram_seg: 3648 KB / 32768 KB
```

## Known Limits

- Battery endurance and thermal validation are not included in this USB-powered
  pass.
- Real microphone acceptance requires `/api/status` to report `audio_real=true`.
- Sensor-side JPEG currently initializes but times out during frame capture on
  the ESP32 DVP receiver; RGB565 raw is used for the V1.0 acceptance build.
- The HTTP token is a development guard only.
