# Emily Badge V1.0 Test Report

| Test | Result | Detail |
| --- | --- | --- |
| status | PASS | {"audio_ready": true, "audio_real": true, "audio_source": "pdm", "camera_format": "RGBP", "camera_probe_only": false, "camera_ready": true, "device": "emily-v1", "events": 48, "firmware": "1.0.0", "ip": "192.168.4.1", "last_error": 0, "pending": 0, "state": "idle", "storage_ready": true, "uploaded": 48, "wifi_ap_ready": true, "wifi_clients": 1} |
| event list | PASS | 48 events |
| unknown file returns 404 | PASS | {"ok":false,"error":-2,"message":"event not found"}<br> |
| bad token rejected | PASS | {"ok":false,"error":-13,"message":"bad token"}<br> |
| photo capture loop | PASS | 10 photos |
| recording and busy conflict | PASS | e000059 963628 bytes |
| pending sync and ack | PASS | 11 files |
| repeat sync skips uploaded | PASS | 0 files |
