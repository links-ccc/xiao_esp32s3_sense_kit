# Emily Badge Device State Machine

```text
booting -> idle -> recording -> idle
              \-> busy/photo -> idle
              \-> error
```

## Rules

- Boot mounts SD, creates `/badge`, `/badge/audio`, `/badge/photo`,
  `/badge/tmp`, `/badge/log`, `manifest.jsonl`, `ack.jsonl`, and `device.json`.
- Files are written to `/badge/tmp/*.part` first.
- A manifest event is appended only after the final rename succeeds.
- `GET /api/v1/file` never changes event state.
- `POST /api/v1/ack` is the only API that changes pending to uploaded.
- Recording and photo capture are mutually exclusive. Photo during recording
  returns HTTP 409.
- On boot, manifest plus ack logs rebuild the in-RAM pending/uploaded index.
- Corrupt JSONL lines are ignored during rebuild.
