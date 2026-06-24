# Emily Badge V2 Device App

This Zephyr app turns the XIAO ESP32S3 Sense plus expansion board into a
local meeting badge recorder:

- records 16 kHz, 16-bit, mono WAV files to SD
- captures OV3660 photos to SD
- stores append-only `manifest.jsonl` and `ack.jsonl`
- serves a SoftAP HTTP UI and `/api/v1` JSON API
- supports PC pull-sync of pending files and uploaded ack

## Build

From the repository root:

```sh
PATH=/Users/links/zephyrproject/.venv/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin \
CCACHE_DIR=/private/tmp/ccache \
CCACHE_TEMPDIR=/private/tmp/ccache/tmp \
/Users/links/zephyrproject/.venv/bin/west build -p always \
  -b xiao_esp32s3_sense/esp32s3/procpu app \
  -- -DSHIELD=xiao_esp32s3_sense_expansion_board
```

## Flash

```sh
/Users/links/zephyrproject/.venv/bin/west flash -d build --port /dev/cu.usbmodem2101
```

After boot, connect the host or phone to:

- SSID: `emilytest`
- Password: `emilytest`
- UI: `http://192.168.4.1:8080/`
- Token: `emily-dev`

The SoftAP can make the computer leave its normal Wi-Fi network while connected.

## Data Layout

On SD:

```text
/badge/
/badge/audio/
/badge/photo/
/badge/tmp/
/badge/log/
/badge/device.json
/badge/manifest.jsonl
/badge/ack.jsonl
```

Capture files are written as `.part` files first. The app renames the completed
file into `audio/` or `photo/`, then appends a manifest event. A sync client
marks an event uploaded by appending to `ack.jsonl`; the manifest is never
rewritten in place.

## PC Sync

```sh
python3 app/tools/sync_client.py \
  --device http://192.168.4.1:8080 \
  --token emily-dev \
  --api-base /api/v1 \
  --out badge-data
```

The client downloads pending files to `badge-data/audio/`, `badge-data/photo/`,
or `badge-data/other/`, verifies the byte count, renames the local `.part` file,
then sends `/api/ack`. A second run should report zero pending files.

## Acceptance Test

With the host connected to the device SoftAP:

```sh
python3 app/tools/verify_v2.py \
  --device http://192.168.4.1:8080 \
  --token emily-dev \
  --photos 10 \
  --record-seconds 30 \
  --report app/docs/device_test_report.md
```

This checks API reachability, auth rejection, unknown event handling, photo
capture, WAV recording, record/photo mutual exclusion, pending sync, ack, and
repeat-sync behavior.

Legacy V1 regression tests remain available through `app/tools/verify_v1.py`
and the old `/api/*` routes.

## Current Hardware Notes

- Battery and thermal endurance are not covered by this app-level test because
  the current setup is USB powered.
- The V1.0 acceptance build uses OV3660 RGB565 raw capture at 800x600 with two
  DVP buffers. Sensor-side JPEG init works, but JPEG frame capture currently
  times out in the ESP32 DVP receiver because DMA is armed for the worst-case
  compressed buffer size.
- `/api/status` exposes `audio_real` and `audio_source`; use these fields to
  distinguish real microphone input from the existing synthetic fallback.
