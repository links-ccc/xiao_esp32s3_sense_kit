# Emily Badge V2 Schemas

## Device

```json
{
  "schema": "badge.device.v1",
  "device_id": "xiao-badge-001",
  "device_name": "XIAO AI Badge",
  "firmware": "0.2.0-device",
  "hardware": "xiao-esp32s3-sense",
  "capabilities": {
    "audio_recording": true,
    "photo_capture": true,
    "sd_storage": true,
    "http_file_streaming": true,
    "ack_status": true
  },
  "api": {
    "version": "v1",
    "base_path": "/api/v1"
  }
}
```

## Status

Key fields: `schema`, `device_id`, `state`, `sd_ready`, `camera_ready`,
`mic_ready`, `mic_real`, `audio_source`, `ip`, `free_heap`, `free_psram`,
`events`, `pending`, `uploaded`, and `last_error`.

## Event

API event objects use `status=pending` until an ack is accepted, then
`status=uploaded`.

```json
{
  "seq": 101,
  "event_id": "e000101",
  "type": "audio",
  "status": "pending",
  "created_ms": 12345678,
  "file_path": "/badge/audio/audio_123.wav",
  "mime": "audio/wav",
  "size_bytes": 960044,
  "duration_ms": 30000,
  "file_url": "/api/v1/file?event_id=e000101"
}
```

The SD manifest keeps both V1-compatible fields (`path`, `content_type`,
`bytes`) and V2 fields (`file_path`, `mime`, `size_bytes`) so upgrades can read
old and new logs.

## Ack

```json
{
  "schema": "badge.ack.v1",
  "event_id": "e000101",
  "client_id": "mac-agent-bridge-001",
  "status": "uploaded",
  "bytes_received": 960044,
  "remote_ref": "mac://local/path/e000101.wav",
  "ack_ms": 12400000
}
```

ACK is idempotent for the same `event_id` and `bytes_received`. Size mismatch is
rejected.
