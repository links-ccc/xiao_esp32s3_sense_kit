# Emily Hardware Validation Samples

These Zephyr samples are split around the six validation points for the Emily
XIAO ESP32S3 Sense hardware stack.

Build from the west workspace root:

```sh
cd /Users/links/code/xiao_seeed_S3
export PATH="/Users/links/zephyrproject/.venv/bin:$PATH"

west build -p always -b xiao_esp32s3_sense/esp32s3/procpu \
  --shield xiao_esp32s3_sense_expansion_board \
  emily_kit/samples/01_all_peripherals_init
```

Replace the final sample path with any of the directories below.

| Sample | Purpose |
| --- | --- |
| `01_all_peripherals_init` | Initialize OLED, button, buzzer alias if present, RTC, SD, audio path, and camera in one firmware. |
| `02_wav_segment_record` | Record 30 minutes of 16 kHz/16-bit/mono WAV in 5-minute segments with per-segment CRC32 in a manifest. |
| `03_record_photo_stress` | Record WAV while capturing 5-10 camera frames, logging photo latency and audio write gaps. |
| `04_softap_hash_download` | Start SoftAP, serve a deterministic 100 MB file, and expose its SHA-256/CRC32 for host-side verification. |
| `05_battery_endurance` | Long-running battery stress: audio segments, periodic photos, syncs, and status/temperature logging. |
| `06_wear_transcription_quality` | Chest-worn field recording workflow with button marker logging for later ASR quality review. |
| `07_ble_beacon` | Start the ESP32-S3 BLE controller and advertise as `Emily S3 BLE`. |
| `08_ai_badge_mvp` | Interactive MVP app: button-controlled AIBundle sessions with `.part` audio segments, bookmark events, and photo events. |

Automated hardware-in-loop validation:

```sh
cd /Users/links/code/xiao_seeed_S3/emily_kit
export PATH="/Users/links/zephyrproject/.venv/bin:$PATH"
python3 samples/tools/emily_hil_validate.py \
  --port /dev/cu.usbmodem2101 \
  --samples 01,02,03,04,05,06
```

The runner builds, flashes, opens the serial monitor, applies per-sample
PASS/FAIL criteria, performs the SoftAP 100 MB SHA-256 download check, and
writes Markdown/JSON reports under `samples/validation_runs/`.

By default the runner does not change the host computer's Wi-Fi network, and
sample 04 reports the 100 MB host download as `MANUAL_REQUIRED`. To let sample
04 auto-connect the Mac to the device SoftAP and run the hash download, pass
`--wifi-interface en0` explicitly; this temporarily disconnects the Mac from its
current Wi-Fi. Alternatively, manually connect the host to `EmilyTest` first and
pass `--assume-softap-connected`.

The connected Emily prototype uses an OV3660 camera. This workspace currently
does not include a Zephyr OV3660 video sensor driver/binding, so the HIL runner
defaults to `--camera-mode ov3660-no-driver`: it disables the unsupported video
path so the firmware reaches `main()` and then fails camera checks explicitly.
After adding a real OV3660 driver, rerun with `--camera-mode zephyr`.

Validation criteria highlights:

- `01`: all required peripherals must report `[PASS]`; buzzer may not be
  skipped; audio must be a real input path rather than synthetic fallback.
- `02`: six 5-minute WAV segments must complete, totaling roughly 57.6 MB of
  16 kHz/16-bit/mono data, with no write or sync failures.
- `03`: 5-10 photos must be captured during recording, max photo latency must
  stay below 5 s, and max audio write gap must stay below 500 ms.
- `04`: host must download exactly 100 MB from SoftAP and match the SHA-256
  advertised by `/hash.txt`.
- `05`: because no battery is connected, the automated run checks USB-powered
  record/photo/sync stress only; battery current/drain is marked skipped.
- `06`: the automated run verifies wear-mode recording artifact generation.
  Actual meeting/expo transcription quality still needs a worn field recording
  plus reference transcript for ASR scoring.

Important hardware notes:

- The connected Emily prototype camera module is OV3660. This workspace now
  describes it as `ovti,ov3660`, but the local Zephyr tree still has no OV3660
  video sensor driver, so the board DTS leaves `zephyr,camera` and the DVP
  camera path disabled until that driver is added.
- The current Zephyr ESP32 I2S driver path does not support the XIAO Sense
  onboard PDM microphone directly. The audio helper therefore tries an enabled
  I2S RX device first, then falls back to deterministic synthetic PCM so the SD,
  WAV, segmentation, and concurrency tests still run repeatably. Serial output
  clearly reports whether audio is `i2s` or `synthetic`.
- Seeed documents the XIAO ESP32S3 Sense onboard SD card CS on GPIO3. The local
  board DTS should be checked before real SD validation if mounting fails.
- The photo samples store raw frames plus a metadata sidecar. Convert or inspect
  them according to the FourCC printed in the sidecar.

SoftAP download check:

```sh
curl http://192.168.4.1:8080/hash.txt
curl http://192.168.4.1:8080/100mb.bin -o 100mb.bin
shasum -a 256 100mb.bin
```
