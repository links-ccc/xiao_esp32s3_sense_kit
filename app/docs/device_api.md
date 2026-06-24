# Emily Badge V2 Device API

Base URL on the device SoftAP:

```text
http://192.168.4.1:8080
```

V2 routes are under `/api/v1`. Mutating routes require either
`X-Badge-Token: emily-dev` or `?token=emily-dev`.

## Routes

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/api/v1/device` | Device identity and capabilities |
| GET | `/api/v1/status` | Runtime and hardware status |
| GET | `/api/v1/events?status=pending&after_seq=0` | Manifest event listing |
| GET | `/api/v1/file?event_id=e000001` | Stream one SD file |
| POST | `/api/v1/photo/capture` | Capture one photo event |
| POST | `/api/v1/record/start` | Start WAV recording |
| POST | `/api/v1/record/stop` | Stop WAV recording and create event |
| POST | `/api/v1/ack` | Mark one event uploaded |

Legacy V1 routes under `/api` are still present for regression tests.

## Sync Flow

1. `GET /api/v1/device`
2. `GET /api/v1/status`
3. `GET /api/v1/events?status=pending`
4. Download each `file_url`.
5. Verify the downloaded byte count equals `size_bytes`.
6. `POST /api/v1/ack` with `event_id`, `client_id`, `status=uploaded`,
   `bytes_received`, and `remote_ref`.
7. Repeat `GET /api/v1/events?status=pending`; uploaded events must not return.

## Current Photo Note

The V2 schema reports the actual `mime` for each photo. The current stable
OV3660 build captures RGB565 raw data as `application/octet-stream`; JPEG can
be made a strict test requirement with `app/tools/verify_v2.py --require-jpeg`
after the JPEG capture path is re-enabled.
