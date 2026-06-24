#!/usr/bin/env python3
"""Pull pending Emily Badge V1.0 files and ack them after local verification."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
from typing import Any
from urllib.error import HTTPError, URLError
from urllib.parse import urljoin
from urllib.parse import urlencode
from urllib.request import Request, urlopen


DEFAULT_DEVICE = "http://192.168.4.1:8080"
DEFAULT_TOKEN = "emily-dev"


class SyncError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fp:
        while True:
            chunk = fp.read(64 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def request_json(
    base: str,
    path: str,
    token: str,
    *,
    method: str = "GET",
    body: dict[str, Any] | None = None,
    timeout: float = 20.0,
) -> dict[str, Any]:
    data = None
    headers = {"X-Badge-Token": token}
    if body is not None:
        data = json.dumps(body, separators=(",", ":")).encode("utf-8")
        headers["Content-Type"] = "application/json"

    req = Request(urljoin(base, path), data=data, method=method, headers=headers)
    try:
        with urlopen(req, timeout=timeout) as resp:
            payload = resp.read()
    except HTTPError as exc:
        detail = exc.read().decode("utf-8", "replace")
        raise SyncError(f"{method} {path} failed: HTTP {exc.code}: {detail}") from exc
    except URLError as exc:
        raise SyncError(f"{method} {path} failed: {exc.reason}") from exc

    try:
        return json.loads(payload.decode("utf-8"))
    except json.JSONDecodeError as exc:
        raise SyncError(f"{method} {path} returned invalid JSON") from exc


def download_file(
    base: str,
    event: dict[str, Any],
    token: str,
    dest: Path,
    timeout: float,
    api_base: str = "/api",
) -> tuple[int, str]:
    url_path = event.get("file_url") or event.get("url")
    if not url_path:
        url_path = api_base.rstrip("/") + "/file?" + urlencode(
            {"event_id": str(event["event_id"])}
        )
    url = urljoin(base, str(url_path))
    tmp = dest.with_suffix(dest.suffix + ".part")
    sha256 = hashlib.sha256()
    received = 0

    req = Request(url, headers={"X-Badge-Token": token})
    with urlopen(req, timeout=timeout) as resp, tmp.open("wb") as fp:
        while True:
            chunk = resp.read(64 * 1024)
            if not chunk:
                break
            fp.write(chunk)
            sha256.update(chunk)
            received += len(chunk)

    expected = int(event.get("bytes", event.get("size_bytes", 0)))
    if received != expected:
        tmp.unlink(missing_ok=True)
        raise SyncError(
            f"{event['event_id']} size mismatch: got {received}, expected {expected}"
        )

    os.replace(tmp, dest)
    return received, sha256.hexdigest()


def event_destination(out_dir: Path, event: dict[str, Any]) -> Path:
    event_type = str(event.get("type", "other"))
    content_type = str(event.get("content_type") or event.get("mime", ""))
    event_id = str(event["event_id"])

    if event_type == "audio":
        subdir, suffix = "audio", ".wav"
    elif event_type == "photo" and content_type == "image/jpeg":
        subdir, suffix = "photo", ".jpg"
    elif event_type == "photo":
        subdir, suffix = "photo", ".bin"
    else:
        subdir, suffix = "other", ".bin"

    target_dir = out_dir / subdir
    target_dir.mkdir(parents=True, exist_ok=True)
    return target_dir / f"{event_id}{suffix}"


def sync_once(args: argparse.Namespace) -> int:
    base = args.device.rstrip("/") + "/"
    api_base = getattr(args, "api_base", "/api").rstrip("/")
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    for name in ("audio", "photo", "other"):
        (out_dir / name).mkdir(exist_ok=True)

    status = request_json(base, f"{api_base}/status", args.token, timeout=args.timeout)
    events = request_json(
        base, f"{api_base}/events?status=pending", args.token, timeout=args.timeout
    ).get("events", [])

    print(
        f"device={status.get('device') or status.get('device_name')} "
        f"fw={status.get('firmware')} "
        f"state={status.get('state')} pending={len(events)}"
    )

    synced = 0
    index_path = out_dir / "sync-index.jsonl"
    with index_path.open("a", encoding="utf-8") as index:
        for event in events:
            dest = event_destination(out_dir, event)
            if dest.exists() and dest.stat().st_size == int(event["bytes"]):
                sha256 = sha256_file(dest)
                received = dest.stat().st_size
                print(f"skip local {event['event_id']} {dest}")
            else:
                received, sha256 = download_file(
                    base, event, args.token, dest, args.timeout, api_base=api_base
                )
                print(f"downloaded {event['event_id']} {received} bytes {dest}")

            if not args.no_ack:
                request_json(
                    base,
                    f"{api_base}/ack",
                    args.token,
                    method="POST",
                    body={
                        "event_id": event["event_id"],
                        "client_id": args.client_id,
                        "bytes_received": received,
                        "remote_ref": f"sha256:{sha256}",
                    },
                    timeout=args.timeout,
                )
                print(f"acked {event['event_id']}")

            index.write(
                json.dumps(
                    {
                        "event_id": event["event_id"],
                        "type": event.get("type"),
                        "bytes": received,
                        "sha256": sha256,
                        "path": str(dest),
                    },
                    separators=(",", ":"),
                )
                + "\n"
            )
            synced += 1

    print(f"synced={synced} out={out_dir}")
    return synced


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", default=DEFAULT_DEVICE, help="device base URL")
    parser.add_argument("--token", default=DEFAULT_TOKEN, help="API token")
    parser.add_argument("--out", default="badge-data", help="local output directory")
    parser.add_argument("--api-base", default="/api", help="API base path")
    parser.add_argument("--client-id", default="pc-sync", help="ack client id")
    parser.add_argument("--timeout", type=float, default=30.0, help="HTTP timeout")
    parser.add_argument("--no-ack", action="store_true", help="download without ack")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    try:
        sync_once(args)
    except SyncError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
