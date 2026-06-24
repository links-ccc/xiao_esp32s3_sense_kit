#!/usr/bin/env python3
"""Run Emily Badge V2 device API acceptance checks against a flashed device."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import struct
import time
from typing import Any, Callable
from urllib.error import HTTPError, URLError
from urllib.parse import urljoin
from urllib.request import Request, urlopen

import sync_client


API_BASE = "/api/v1"


def post_json(base: str, path: str, token: str, timeout: float) -> dict[str, Any]:
    return sync_client.request_json(
        base, path, token, method="POST", body={}, timeout=timeout
    )


def expect_http_status(
    base: str,
    path: str,
    *,
    method: str,
    token: str,
    expected: int,
    timeout: float,
) -> str:
    req = Request(
        urljoin(base, path),
        data=b"{}" if method == "POST" else None,
        method=method,
        headers={"X-Badge-Token": token, "Content-Type": "application/json"},
    )
    try:
        with urlopen(req, timeout=timeout) as resp:
            body = resp.read().decode("utf-8", "replace")
            code = resp.status
    except HTTPError as exc:
        body = exc.read().decode("utf-8", "replace")
        code = exc.code
    except URLError as exc:
        raise AssertionError(f"{method} {path} failed: {exc.reason}") from exc

    if code != expected:
        raise AssertionError(f"expected HTTP {expected}, got {code}: {body}")
    return body


def validate_jpeg(path: Path) -> None:
    data = path.read_bytes()
    if len(data) < 4 or data[:2] != b"\xff\xd8" or data[-2:] != b"\xff\xd9":
        raise AssertionError(f"{path} is not a complete JPEG")


def validate_wav(path: Path, min_seconds: float) -> None:
    data = path.read_bytes()
    if len(data) < 44 or data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise AssertionError(f"{path} is not a RIFF/WAVE file")
    channels = struct.unpack_from("<H", data, 22)[0]
    sample_rate = struct.unpack_from("<I", data, 24)[0]
    bits = struct.unpack_from("<H", data, 34)[0]
    data_size = struct.unpack_from("<I", data, 40)[0]
    duration = data_size / (sample_rate * channels * (bits / 8))
    if channels != 1 or sample_rate != 16000 or bits != 16:
        raise AssertionError(
            f"unexpected WAV format: {sample_rate} Hz {bits}-bit {channels} ch"
        )
    if duration < max(1.0, min_seconds - 2.0):
        raise AssertionError(f"WAV too short: {duration:.2f}s")


def event_from_response(response: dict[str, Any]) -> dict[str, Any]:
    event = response.get("event")
    if not isinstance(event, dict):
        raise AssertionError(f"missing event in response: {response}")
    if "size_bytes" not in event:
        raise AssertionError(f"missing size_bytes in event: {event}")
    return event


def download_for_check(
    base: str,
    event: dict[str, Any],
    token: str,
    out_dir: Path,
    timeout: float,
) -> Path:
    dest = sync_client.event_destination(out_dir, event)
    sync_client.download_file(
        base, event, token, dest, timeout, api_base=API_BASE
    )
    return dest


class Report:
    def __init__(self) -> None:
        self.rows: list[tuple[str, str, str]] = []

    def run(self, name: str, fn: Callable[[], str | None]) -> None:
        try:
            detail = fn() or ""
        except Exception as exc:  # noqa: BLE001 - test runner must keep going.
            self.rows.append((name, "FAIL", str(exc)))
        else:
            self.rows.append((name, "PASS", detail))

    def failed(self) -> bool:
        return any(status == "FAIL" for _, status, _ in self.rows)

    def markdown(self) -> str:
        lines = [
            "# Emily Badge V2 Device Test Report",
            "",
            "| Test | Result | Detail |",
            "| --- | --- | --- |",
        ]
        for name, status, detail in self.rows:
            safe = detail.replace("|", "\\|").replace("\n", "<br>")
            lines.append(f"| {name} | {status} | {safe} |")
        lines.append("")
        return "\n".join(lines)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", default=sync_client.DEFAULT_DEVICE)
    parser.add_argument("--token", default=sync_client.DEFAULT_TOKEN)
    parser.add_argument("--out", default="badge-verify-v2")
    parser.add_argument("--photos", type=int, default=10)
    parser.add_argument("--record-seconds", type=float, default=30.0)
    parser.add_argument("--timeout", type=float, default=30.0)
    parser.add_argument("--report", default="app/docs/device_test_report.md")
    parser.add_argument(
        "--require-jpeg",
        action="store_true",
        help="fail photo tests unless V2 photo events report image/jpeg",
    )
    parser.add_argument(
        "--skip-mutating",
        action="store_true",
        help="only check read-only API reachability",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    base = args.device.rstrip("/") + "/"
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    report = Report()

    def check_device() -> str:
        device = sync_client.request_json(
            base, f"{API_BASE}/device", args.token, timeout=args.timeout
        )
        if device.get("schema") != "badge.device.v1":
            raise AssertionError(f"bad device schema: {device}")
        caps = device.get("capabilities", {})
        for key in ("audio_recording", "photo_capture", "sd_storage"):
            if caps.get(key) is not True:
                raise AssertionError(f"missing capability {key}: {device}")
        return json.dumps(device, sort_keys=True)

    def check_status() -> str:
        status = sync_client.request_json(
            base, f"{API_BASE}/status", args.token, timeout=args.timeout
        )
        if status.get("schema") != "badge.status.v1":
            raise AssertionError(f"bad status schema: {status}")
        for key in ("sd_ready", "camera_ready", "mic_ready", "ip"):
            if key not in status:
                raise AssertionError(f"missing status field {key}: {status}")
        return json.dumps(status, sort_keys=True)

    report.run("device", check_device)
    report.run("status", check_status)
    report.run(
        "event list",
        lambda: f"{len(sync_client.request_json(base, f'{API_BASE}/events?status=all', args.token, timeout=args.timeout).get('events', []))} events",
    )
    report.run(
        "unknown file returns 404",
        lambda: expect_http_status(
            base,
            f"{API_BASE}/file?event_id=missing",
            method="GET",
            token=args.token,
            expected=404,
            timeout=args.timeout,
        ),
    )

    if not args.skip_mutating:
        report.run(
            "bad token rejected",
            lambda: expect_http_status(
                base,
                f"{API_BASE}/photo/capture",
                method="POST",
                token="bad-token",
                expected=401,
                timeout=args.timeout,
            ),
        )

        def take_photos() -> str:
            captured = 0
            for _ in range(args.photos):
                event = event_from_response(
                    post_json(
                        base, f"{API_BASE}/photo/capture", args.token, args.timeout
                    )
                )
                path = download_for_check(base, event, args.token, out_dir, args.timeout)
                mime = str(event.get("mime", ""))
                if args.require_jpeg and mime != "image/jpeg":
                    raise AssertionError(f"photo is {mime}, not image/jpeg")
                if mime == "image/jpeg":
                    validate_jpeg(path)
                elif path.stat().st_size != int(event["size_bytes"]):
                    raise AssertionError(f"{path} size mismatch")
                captured += 1
            return f"{captured} photos"

        report.run("photo capture loop", take_photos)

        def record_and_check_busy() -> str:
            post_json(base, f"{API_BASE}/record/start", args.token, args.timeout)
            time.sleep(1.0)
            expect_http_status(
                base,
                f"{API_BASE}/photo/capture",
                method="POST",
                token=args.token,
                expected=409,
                timeout=args.timeout,
            )
            remaining = max(0.0, args.record_seconds - 1.0)
            if remaining > 0:
                time.sleep(remaining)
            event = event_from_response(
                post_json(base, f"{API_BASE}/record/stop", args.token, args.timeout)
            )
            path = download_for_check(base, event, args.token, out_dir, args.timeout)
            validate_wav(path, args.record_seconds)
            return f"{event['event_id']} {path.stat().st_size} bytes"

        report.run("recording and busy conflict", record_and_check_busy)

        def sync_pending() -> str:
            sync_args = argparse.Namespace(
                device=base,
                token=args.token,
                out=str(out_dir / "synced"),
                client_id="verify-v2",
                timeout=args.timeout,
                no_ack=False,
                api_base=API_BASE,
            )
            count = sync_client.sync_once(sync_args)
            return f"{count} files"

        report.run("pending sync and ack", sync_pending)

        def repeat_sync() -> str:
            detail = sync_pending()
            if not detail.startswith("0 "):
                raise AssertionError(f"repeat sync downloaded pending data: {detail}")
            return detail

        report.run("repeat sync skips uploaded", repeat_sync)

    report_path = Path(args.report)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(report.markdown(), encoding="utf-8")
    print(report.markdown())
    print(f"report={report_path}")
    return 1 if report.failed() else 0


if __name__ == "__main__":
    raise SystemExit(main())
