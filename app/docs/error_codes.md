# Emily Badge V2 Error Codes

All V2 non-file errors return JSON:

```json
{
  "ok": false,
  "schema": "badge.error.v1",
  "error": -2,
  "code": "event_not_found",
  "message": "event not found"
}
```

| HTTP | Code | Meaning |
| --- | --- | --- |
| 400 | `bad_request` | Missing or invalid request data |
| 400 | `size_mismatch` | ACK byte count does not match the manifest |
| 401 | `unauthorized` | Missing or incorrect dev token |
| 404 | `event_not_found` | No manifest event for `event_id` |
| 404 | `file_missing` | Event exists but the SD file is absent |
| 409 | `device_busy` | Recording/capture state conflict |
| 500 | `sd_not_ready` | Storage operation failed |
| 500 | `camera_not_ready` | Camera operation failed |
| 500 | `mic_not_ready` | Audio start failed |
| 500 | `response_too_large` | JSON response exceeded the static buffer |
