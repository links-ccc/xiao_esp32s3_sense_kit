# Emily Badge V2 Device Test Report

V2 device API implementation has been added. Hardware API verification must be
run while the host is connected to the device SoftAP:

```sh
python3 app/tools/verify_v2.py \
  --device http://192.168.4.1:8080 \
  --token emily-dev \
  --photos 10 \
  --record-seconds 30 \
  --report app/docs/device_test_report.md
```

Keep the development machine on its normal network when possible; use router
STA mode for LAN sync to avoid losing the working network path.
