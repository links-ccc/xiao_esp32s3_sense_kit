# Emily Badge Legacy HTTP API

V2 Mac Bridge routes are documented in `device_api.md` and live under
`/api/v1`. The routes below are retained for V1 regression testing.

Base URL on SoftAP:

```text
http://192.168.4.1:8080
```

Mutating routes require either:

```text
X-Badge-Token: emily-dev
```

or:

```text
?token=emily-dev
```

## Routes

### GET /

Returns the embedded browser UI.

### GET /api/status

Returns device state.

```sh
curl http://192.168.4.1:8080/api/status
```

Key fields:

- `storage_ready`
- `camera_ready`
- `camera_format`
- `audio_ready`
- `audio_real`
- `audio_source`
- `wifi_ap_ready`
- `events`
- `pending`
- `uploaded`
- `last_error`

### GET /api/events

Lists manifest events.

```sh
curl 'http://192.168.4.1:8080/api/events?status=pending'
curl 'http://192.168.4.1:8080/api/events?status=all&after_seq=10'
```

Supported `status` values:

- `all`
- `pending`
- `uploaded`

### GET /api/file

Streams one event file from SD.

```sh
curl -o e000001.jpg \
  'http://192.168.4.1:8080/api/file?event_id=e000001'
```

The app streams SD chunks and does not load the whole file into RAM.

### POST /api/capture/photo

Captures one photo and creates a manifest event.

```sh
curl -X POST -H 'X-Badge-Token: emily-dev' \
  http://192.168.4.1:8080/api/capture/photo
```

Expected success:

```json
{"ok":true,"event":{"event_id":"e000001","type":"photo","status":"pending"}}
```

If recording is active, the route returns HTTP 409.

### POST /api/record/start

Starts WAV recording.

```sh
curl -X POST -H 'X-Badge-Token: emily-dev' \
  http://192.168.4.1:8080/api/record/start
```

Expected success:

```json
{"ok":true,"state":"recording"}
```

### POST /api/record/stop

Stops recording, finalizes the WAV header, renames the `.part` file, and appends
the audio manifest event.

```sh
curl -X POST -H 'X-Badge-Token: emily-dev' \
  http://192.168.4.1:8080/api/record/stop
```

### POST /api/ack

Marks one event uploaded when `bytes_received` exactly matches the manifest size.

```sh
curl -X POST -H 'X-Badge-Token: emily-dev' \
  -H 'Content-Type: application/json' \
  -d '{"event_id":"e000001","client_id":"pc","bytes_received":12345,"remote_ref":"sha256:..."}' \
  http://192.168.4.1:8080/api/ack
```

Wrong sizes are rejected and do not mark the event uploaded.

## Error Responses

Errors are JSON except for interrupted file downloads.

```json
{"ok":false,"error":-2,"message":"event not found"}
```

Common HTTP status codes:

- 400: missing or invalid request data
- 401: bad token
- 404: route, event, or file not found
- 409: device busy
- 413: request too large
- 503: hardware or storage route unavailable
