# Emily Badge V1.0 Test Plan

## Setup

- Board: XIAO ESP32S3 Sense with expansion board
- Camera: OV3660
- Storage: FAT32 microSD
- Power: USB for this validation pass
- Host network: connect to `emilytest`
- Device URL: `http://192.168.4.1:8080`

Battery endurance, thermal rise, and wearable field transcription quality are
out of scope for the USB-powered app validation run.

## Automated Command

```sh
python3 app/tools/verify_v1.py \
  --device http://192.168.4.1:8080 \
  --token emily-dev \
  --photos 10 \
  --record-seconds 30 \
  --report app/docs/test_report.md
```

## Acceptance Matrix

| ID | Check | Automated Standard |
| --- | --- | --- |
| V1-SD-01 | SD init and directories | `/api/status` returns `storage_ready=true`; file creation succeeds through capture and record routes. |
| V1-CAM-01 | Camera init | `/api/status` returns `camera_ready=true`; 10 `POST /api/capture/photo` calls create downloadable files. |
| V1-CAM-02 | OV3660 photo data | Photo downloads match manifest byte count; JPEG SOI/EOI is checked automatically only when `content_type=image/jpeg`. |
| V1-AUD-01 | Mic init | `/api/status` returns `audio_ready=true`; `audio_real=true` is required for real microphone validation. |
| V1-AUD-02 | WAV recording | 30 second record creates RIFF/WAVE, 16 kHz, 16-bit, mono, duration at least 28 seconds. |
| V1-API-01 | Status/events/file API | `/api/status`, `/api/events`, and `/api/file` return valid responses. |
| V1-API-02 | Token guard | Mutating route with wrong token returns HTTP 401. |
| V1-API-03 | Error behavior | Unknown event download returns HTTP 404. |
| V1-BUSY-01 | Record/photo mutual exclusion | Photo during active recording returns HTTP 409. |
| V1-SYNC-01 | Pending sync | `sync_client.py` downloads all pending files and verifies byte count. |
| V1-SYNC-02 | Ack persistence model | Ack appends to `ack.jsonl`; repeated sync reports zero pending files. |

## Manual Hardware Observations

Record these in the test report after an actual device run:

- Serial boot log showing storage, camera, audio, SoftAP, and HTTP startup.
- `/api/status` JSON before and after capture.
- One downloaded JPEG opened on the host.
- One downloaded WAV played on the host.
- Any camera timeout, SD write error, or audio fallback flag.

## Failure Routing

- SD mount or file errors: inspect devicetree SD pin mapping and FATFS logs.
- Camera init/capture errors: inspect OV3660 format, frame size, DVP buffer count, DMA, and PSRAM logs.
- Audio false/synthetic source: inspect microphone driver path before accepting real recording.
- HTTP timeout: verify host is still connected to `emilytest`.
- Ack mismatch: compare manifest `bytes` with local file size before retrying.
