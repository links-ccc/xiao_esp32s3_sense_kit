# Mac Bridge Device Contract

The device is a data source only. It does not perform transcription, summaries,
cloud upload, account auth, or workstation-side integration.

## Required Client Behavior

- Treat `device_id` as stable.
- Use `seq` for incremental scans with `after_seq`.
- Download via `file_url` and verify `size_bytes`.
- ACK only after local file persistence succeeds.
- Send `status=uploaded` in ACK bodies.
- Retry ACK safely; duplicate ACK with the same byte count is accepted.
- Do not assume all photo events are JPEG. Inspect `mime`.

## Test Command

```sh
python3 app/tools/verify_v2.py \
  --device http://192.168.4.1:8080 \
  --token emily-dev \
  --photos 10 \
  --record-seconds 30 \
  --report app/docs/device_test_report.md
```

Use `--require-jpeg` when the JPEG camera path is the acceptance target.
