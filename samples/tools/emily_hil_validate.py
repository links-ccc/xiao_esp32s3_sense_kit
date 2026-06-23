#!/usr/bin/env python3
#
# SPDX-License-Identifier: Apache-2.0

"""Hardware-in-loop validation runner for the Emily Zephyr samples."""

from __future__ import annotations

import argparse
import dataclasses
import datetime as dt
import glob
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import time
import urllib.request

import serial


AP_SSID = "EmilyTest"
AP_PSK = "emily12345"
AP_HASH_URL = "http://192.168.4.1:8080/hash.txt"
AP_FILE_URL = "http://192.168.4.1:8080/100mb.bin"
EXPECTED_FILE_BYTES = 100 * 1024 * 1024
EXPECTED_WAV_30M_BYTES = 30 * 60 * 16000 * 2
EXPECTED_WAV_3M_BYTES = 3 * 60 * 16000 * 2


ROOT = Path(__file__).resolve().parents[2]
WEST_ROOT = ROOT.parent


@dataclasses.dataclass(frozen=True)
class SampleStandard:
    sample_id: str
    path: str
    title: str
    timeout_s: int
    completion_regex: str | None
    required_regexes: tuple[str, ...] = ()
    camera_required: bool = False
    require_real_audio: bool = False
    run_softap_download: bool = False
    min_sync_count: int = 0
    min_photo_count: int = 0
    manual_note: str | None = None


STANDARDS: dict[str, SampleStandard] = {
    "01": SampleStandard(
        sample_id="01",
        path="samples/01_all_peripherals_init",
        title="All peripherals initialize in one firmware",
        timeout_s=90,
        completion_regex=r"01 complete",
        required_regexes=(
            r"\[PASS\] OLED display",
            r"\[PASS\] button sw0",
            r"\[PASS\] buzzer0 alias",
            r"\[PASS\] RTC",
            r"\[PASS\] SD mount/write",
            r"\[PASS\] audio subsystem",
            r"\[PASS\] camera start",
            r"\[PASS\] camera capture to SD",
        ),
        camera_required=True,
        require_real_audio=True,
    ),
    "02": SampleStandard(
        sample_id="02",
        path="samples/02_wav_segment_record",
        title="30 minute 16 kHz/16-bit/mono segmented WAV recording",
        timeout_s=1900,
        completion_regex=(
            r"(?:02 complete|\[FAIL\] SD mount|\[FAIL\] create data dir|"
            r"\[FAIL\] open manifest|\[FAIL\] audio start)"
        ),
        required_regexes=(r"segment 5 done bytes=\d+ crc32=[0-9a-fA-F]+ ret=0",),
        require_real_audio=True,
    ),
    "03": SampleStandard(
        sample_id="03",
        path="samples/03_record_photo_stress",
        title="Record while capturing 5-10 photos without audio gaps",
        timeout_s=260,
        completion_regex=r"(?:03 complete photos=\d+|\[FAIL\] SD mount|\[FAIL\] open wav|\[FAIL\] audio start)",
        camera_required=True,
        require_real_audio=True,
    ),
    "04": SampleStandard(
        sample_id="04",
        path="samples/04_softap_hash_download",
        title="SoftAP 100 MB download with host SHA-256 verification",
        timeout_s=420,
        completion_regex=r"HTTP server ready:",
        required_regexes=(r"SoftAP enabled", r"Expected: .*sha256="),
        run_softap_download=True,
    ),
    "05": SampleStandard(
        sample_id="05",
        path="samples/05_battery_endurance",
        title="USB-powered endurance stress: recording + photo + sync",
        timeout_s=100,
        completion_regex=r"(?:05 complete|\[FAIL\] SD mount|\[FAIL\] open first segment|\[FAIL\] audio start)",
        required_regexes=(r"\[PASS\] open first segment",),
        camera_required=True,
        require_real_audio=True,
        min_sync_count=1,
        min_photo_count=1,
        manual_note="Battery drain/current is skipped because no battery is connected.",
    ),
    "06": SampleStandard(
        sample_id="06",
        path="samples/06_wear_transcription_quality",
        title="Wear-mode capture for later transcription quality scoring",
        timeout_s=380,
        completion_regex=(
            r"(?:wear segment 0 closed bytes=\d+ crc=[0-9a-fA-F]+|"
            r"\[FAIL\] SD mount|\[FAIL\] open session|\[FAIL\] open markers|"
            r"\[FAIL\] audio start|\[FAIL\] open first segment)"
        ),
        require_real_audio=True,
        manual_note=(
            "Actual meeting/expo transcription quality requires a worn-field "
            "recording plus reference transcript; this runner validates capture "
            "readiness and artifact generation only."
        ),
    ),
}


CRASH_PATTERNS = (
    "Guru Meditation",
    "ASSERTION FAIL",
    "FATAL ERROR",
    "Unhandled exception",
    "Stack sentinel",
    "ZEPHYR FATAL ERROR",
)


def run_checked(cmd: list[str], cwd: Path, timeout_s: int | None = None) -> str:
    print("+ " + " ".join(cmd), flush=True)
    env = os.environ.copy()
    path_entries = [str(Path(cmd[0]).parent), str(Path(sys.executable).parent)]
    if os.environ.get("VIRTUAL_ENV"):
        path_entries.append(str(Path(os.environ["VIRTUAL_ENV"]) / "bin"))
    path_entries.append(env.get("PATH", ""))
    env["PATH"] = os.pathsep.join(path_entries)
    completed = subprocess.run(
        cmd,
        cwd=cwd,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout_s,
        check=False,
    )
    if completed.returncode != 0:
        raise RuntimeError(
            f"command failed ({completed.returncode}): {' '.join(cmd)}\n"
            f"{completed.stdout}"
        )
    return completed.stdout


def build_overlays(args: argparse.Namespace, standard: SampleStandard) -> list[Path]:
    overlays: list[Path] = []

    if standard.camera_required and args.camera_mode == "ov3660-no-driver":
        overlays.append(ROOT / "samples" / "tools" / "ov3660_no_zephyr_driver.overlay")

    overlays.extend(args.extra_overlay or [])
    return overlays


def build_extra_confs(args: argparse.Namespace, standard: SampleStandard) -> list[Path]:
    confs: list[Path] = []

    if standard.camera_required and args.camera_mode == "ov3660-no-driver":
        confs.append(ROOT / "samples" / "tools" / "ov3660_no_zephyr_driver.conf")

    confs.extend(args.extra_conf or [])
    return confs


def discover_port() -> str:
    candidates = []
    for pattern in ("/dev/cu.usbmodem*", "/dev/cu.SLAB_USBtoUART*", "/dev/cu.wchusbserial*"):
        candidates.extend(glob.glob(pattern))
    candidates = sorted(set(candidates))
    if not candidates:
        raise RuntimeError("No USB serial port found. Set --port explicitly.")
    return candidates[0]


def wait_for_port(port: str, timeout_s: int = 20) -> None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if Path(port).exists():
            return
        time.sleep(0.25)
    raise TimeoutError(f"serial port did not reappear: {port}")


def build_sample(args: argparse.Namespace, standard: SampleStandard, build_dir: Path) -> None:
    app_path = ROOT / standard.path
    try:
        app_arg = str(app_path.relative_to(args.west_root))
    except ValueError:
        app_arg = str(app_path)
    cmd = [
        args.west,
        "build",
        "-p",
        "always",
        "-b",
        args.board,
        "--shield",
        args.shield,
        app_arg,
        "-d",
        str(build_dir),
    ]
    cmake_args = []
    overlays = build_overlays(args, standard)
    extra_confs = build_extra_confs(args, standard)
    if overlays:
        cmake_args.append("-DDTC_OVERLAY_FILE=" + ";".join(str(path) for path in overlays))
    if extra_confs:
        cmake_args.append("-DEXTRA_CONF_FILE=" + ";".join(str(path) for path in extra_confs))
    if cmake_args:
        cmd.extend(["--", *cmake_args])
    run_checked(cmd, cwd=args.west_root, timeout_s=300)


def flash_sample(args: argparse.Namespace, build_dir: Path) -> None:
    cmd = [
        args.west,
        "flash",
        "-d",
        str(build_dir),
        "--esp-device",
        args.port,
        "--esp-baud-rate",
        str(args.flash_baud),
    ]
    run_checked(cmd, cwd=args.west_root, timeout_s=180)
    wait_for_port(args.port)


def read_serial_log(port: str, baud: int, timeout_s: int,
                    stop_regex: str | None = None, settle_s: int = 3,
                    reset_before_monitor: bool = False) -> str:
    deadline = time.monotonic() + timeout_s
    chunks: list[str] = []
    open_deadline = time.monotonic() + 15
    last_error: Exception | None = None
    stop_deadline: float | None = None

    while time.monotonic() < open_deadline:
        try:
            serial_port = serial.Serial(
                port,
                baudrate=baud,
                timeout=0.2,
                dsrdtr=False,
                rtscts=False,
            )
            break
        except Exception as exc:  # pragma: no cover - hardware dependent
            last_error = exc
            time.sleep(0.25)
    else:
        raise RuntimeError(f"Could not open serial port {port}: {last_error}")

    with serial_port as ser:
        ser.dtr = False
        ser.rts = False
        time.sleep(0.1)
        if reset_before_monitor:
            ser.rts = True
            time.sleep(0.2)
            ser.rts = False
            ser.dtr = False

        while time.monotonic() < deadline:
            raw = ser.readline()
            if not raw:
                if stop_deadline is not None and time.monotonic() >= stop_deadline:
                    break
                continue
            text = raw.decode("utf-8", errors="replace")
            print(text, end="", flush=True)
            chunks.append(text)
            if stop_regex and stop_deadline is None and re.search(stop_regex, "".join(chunks)):
                stop_deadline = time.monotonic() + settle_s

    return "".join(chunks)


def parse_hash_txt(text: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in text.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            result[key.strip()] = value.strip()
    return result


def connect_wifi(interface: str | None) -> str:
    if not interface:
        return "wifi connect skipped; assuming host is already on EmilyTest"
    if platform.system() != "Darwin":
        return "wifi connect skipped because automatic connect is only implemented for macOS"

    cmd = ["networksetup", "-setairportnetwork", interface, AP_SSID, AP_PSK]
    completed = subprocess.run(
        cmd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
        timeout=60,
    )
    if completed.returncode != 0:
        raise RuntimeError(f"wifi connect failed: {completed.stdout}")
    time.sleep(8)
    return f"connected macOS Wi-Fi interface {interface} to {AP_SSID}"


def run_softap_download(interface: str | None, assume_connected: bool = False) -> dict[str, object]:
    if not interface and not assume_connected:
        return {
            "ok": None,
            "manual_required": True,
            "error": (
                "host 100 MB download skipped; pass --wifi-interface en0 to let "
                "the runner switch Wi-Fi, or manually connect to EmilyTest and "
                "pass --assume-softap-connected"
            ),
        }

    note = connect_wifi(interface)

    with urllib.request.urlopen(AP_HASH_URL, timeout=30) as response:
        hash_text = response.read().decode("utf-8", errors="replace")
    expected = parse_hash_txt(hash_text)

    sha = hashlib.sha256()
    total = 0
    started = time.monotonic()
    with urllib.request.urlopen(AP_FILE_URL, timeout=180) as response:
        while True:
            block = response.read(64 * 1024)
            if not block:
                break
            sha.update(block)
            total += len(block)

    elapsed = time.monotonic() - started
    actual_sha = sha.hexdigest()
    return {
        "wifi": note,
        "hash_txt": hash_text.strip(),
        "expected_sha256": expected.get("sha256", ""),
        "expected_size": int(expected.get("size", "0") or "0"),
        "actual_sha256": actual_sha,
        "actual_size": total,
        "elapsed_s": round(elapsed, 3),
        "ok": (
            total == EXPECTED_FILE_BYTES
            and total == int(expected.get("size", "0") or "0")
            and actual_sha == expected.get("sha256", "")
        ),
    }


def validate_standard(
    standard: SampleStandard,
    log: str,
    network_result: dict[str, object] | None,
    camera_mode: str,
) -> dict[str, object]:
    failures: list[str] = []
    warnings: list[str] = []
    ov3660_probe_only = standard.camera_required and camera_mode == "ov3660-no-driver"

    for pattern in CRASH_PATTERNS:
        if pattern in log:
            failures.append(f"crash/fatal pattern found: {pattern}")

    fail_lines = [line for line in log.splitlines() if "[FAIL]" in line]
    failures.extend(fail_lines)

    for regex in standard.required_regexes:
        if ov3660_probe_only and regex == r"\[PASS\] camera capture to SD":
            continue
        if re.search(regex, log) is None:
            failures.append(f"missing required log regex: {regex}")

    if standard.completion_regex and re.search(standard.completion_regex, log) is None:
        failures.append(f"missing completion regex: {standard.completion_regex}")

    if ov3660_probe_only and re.search(r"ov3660-probe|camera sensor: OV3660", log) is None:
        failures.append("OV3660 sensor probe did not complete")

    if standard.require_real_audio and (
        "synthetic PCM fallback" in log
        or "microphone is not real input" in log
        or re.search(r"audio_source,?.*synthetic|source=synthetic|audio source: synthetic", log)
    ):
        failures.append("microphone/audio input was synthetic, not real captured audio")

    if standard.sample_id == "01" and "[SKIP] buzzer0 alias" in log:
        failures.append("buzzer was skipped because buzzer0 alias is missing")

    if standard.sample_id == "02":
        segments = re.findall(r"segment (\d+) done bytes=(\d+) crc32=([0-9a-fA-F]+) ret=(-?\d+)", log)
        if len(segments) != 6:
            failures.append(f"expected 6 completed WAV segments, saw {len(segments)}")
        total = 0
        for seg_s, bytes_s, _crc, ret_s in segments:
            seg = int(seg_s)
            byte_count = int(bytes_s)
            ret = int(ret_s)
            total += byte_count
            if ret != 0:
                failures.append(f"segment {seg} ended ret={ret}")
            if not (9_500_000 <= byte_count <= 9_700_000):
                failures.append(f"segment {seg} byte count out of range: {byte_count}")
        if segments and not (EXPECTED_WAV_30M_BYTES * 0.98 <= total <= EXPECTED_WAV_30M_BYTES * 1.02):
            failures.append(f"30 minute WAV total bytes out of range: {total}")

    if standard.sample_id == "03":
        match = re.search(
            r"03 complete photos=(\d+) max_photo_latency_ms=(\d+) max_audio_gap_ms=(\d+) bytes=(\d+)",
            log,
        )
        if not match:
            failures.append("missing photo stress summary")
        else:
            photos = int(match.group(1))
            max_latency = int(match.group(2))
            max_gap = int(match.group(3))
            bytes_written = int(match.group(4))
            if ov3660_probe_only and photos != 0:
                failures.append(f"expected no frame captures without video driver, saw {photos}")
            elif not ov3660_probe_only and not (5 <= photos <= 10):
                failures.append(f"photo count outside 5-10: {photos}")
            if not ov3660_probe_only and max_latency > 5000:
                failures.append(f"photo latency too high: {max_latency} ms")
            if max_gap > 500:
                failures.append(f"audio write gap too high: {max_gap} ms")
            if not (EXPECTED_WAV_3M_BYTES * 0.95 <= bytes_written <= EXPECTED_WAV_3M_BYTES * 1.05):
                failures.append(f"3 minute WAV byte count out of range: {bytes_written}")

    if standard.sample_id == "04":
        if network_result is None:
            failures.append("SoftAP download was not executed")
        elif network_result.get("manual_required"):
            warnings.append(str(network_result.get("error")))
        elif not network_result.get("ok"):
            failures.append(f"SoftAP download/hash check failed: {network_result}")

    if standard.min_sync_count:
        sync_count = len(re.findall(r"battery sync", log))
        if sync_count < standard.min_sync_count:
            failures.append(f"expected at least {standard.min_sync_count} sync logs, saw {sync_count}")

    if standard.min_photo_count and not ov3660_probe_only:
        photo_count = len(re.findall(r"battery photo", log))
        if photo_count < standard.min_photo_count:
            failures.append(f"expected at least {standard.min_photo_count} photo logs, saw {photo_count}")

    banner_count = len(re.findall(r"=== Emily validation:", log))
    if banner_count > 1:
        failures.append(f"device appears to have rebooted during test; banner count={banner_count}")

    if standard.manual_note:
        warnings.append(standard.manual_note)

    manual_required = (
        isinstance(network_result, dict) and bool(network_result.get("manual_required"))
    )
    status = "FAIL" if failures else ("MANUAL_REQUIRED" if manual_required else "PASS")
    return {
        "status": status,
        "failures": failures,
        "warnings": warnings,
        "network": network_result,
    }


def run_one(args: argparse.Namespace, standard: SampleStandard, run_dir: Path) -> dict[str, object]:
    build_dir = args.build_root / f"emily_hil_{standard.sample_id}"
    log_path = run_dir / f"{standard.sample_id}.log"
    network_result = None
    overlays = build_overlays(args, standard)
    extra_confs = build_extra_confs(args, standard)

    started = dt.datetime.now(dt.UTC)
    if not args.skip_build:
        build_sample(args, standard, build_dir)
    if not args.skip_flash:
        flash_sample(args, build_dir)

    log = read_serial_log(
        args.port,
        args.monitor_baud,
        standard.timeout_s,
        stop_regex=standard.completion_regex,
        reset_before_monitor=args.reset_before_monitor,
    )

    if standard.run_softap_download:
        try:
            network_result = run_softap_download(
                args.wifi_interface,
                assume_connected=args.assume_softap_connected,
            )
        except Exception as exc:
            network_result = {"ok": False, "error": str(exc)}

    log_path.write_text(log, encoding="utf-8")
    validation = validate_standard(standard, log, network_result, args.camera_mode)
    finished = dt.datetime.now(dt.UTC)

    return {
        "sample_id": standard.sample_id,
        "title": standard.title,
        "path": standard.path,
        "status": validation["status"],
        "failures": validation["failures"],
        "warnings": validation["warnings"],
        "network": validation["network"],
        "camera_mode": args.camera_mode,
        "build_overlays": [str(path) for path in overlays],
        "build_extra_confs": [str(path) for path in extra_confs],
        "log_path": str(log_path),
        "started_utc": started.isoformat(),
        "finished_utc": finished.isoformat(),
        "duration_s": round((finished - started).total_seconds(), 3),
    }


def write_report(run_dir: Path, results: list[dict[str, object]]) -> tuple[Path, Path]:
    json_path = run_dir / "report.json"
    md_path = run_dir / "report.md"
    json_path.write_text(json.dumps(results, indent=2), encoding="utf-8")

    lines = [
        "# Emily HIL Validation Report",
        "",
        f"Generated: {dt.datetime.now(dt.UTC).isoformat()}",
        "",
        "| Sample | Status | Notes | Log |",
        "| --- | --- | --- | --- |",
    ]
    for result in results:
        notes = []
        notes.extend(result["failures"])
        notes.extend(result["warnings"])
        for overlay in result.get("build_overlays", []):
            notes.append(f"overlay={overlay}")
        for conf in result.get("build_extra_confs", []):
            notes.append(f"extra_conf={conf}")
        if result["network"]:
            network = result["network"]
            if isinstance(network, dict):
                notes.append(
                    f"network size={network.get('actual_size')} sha256={network.get('actual_sha256')}"
                )
        note_text = "<br>".join(str(note).replace("|", "\\|") for note in notes) or "ok"
        lines.append(
            f"| {result['sample_id']} {result['title']} | {result['status']} | {note_text} | {result['log_path']} |"
        )

    md_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return md_path, json_path


def print_standards() -> None:
    for standard in STANDARDS.values():
        print(f"{standard.sample_id}: {standard.title}")
        print(f"  sample: {standard.path}")
        print(f"  timeout_s: {standard.timeout_s}")
        if standard.completion_regex:
            print(f"  completion: {standard.completion_regex}")
        for regex in standard.required_regexes:
            print(f"  required: {regex}")
        if standard.require_real_audio:
            print("  required: real microphone/audio source, not synthetic fallback")
        if standard.camera_required:
            print("  required: camera sensor probe; frame capture requires zephyr camera mode")
        if standard.run_softap_download:
            print("  required: host downloads 100 MB and SHA-256 matches /hash.txt")
        if standard.min_sync_count:
            print(f"  required: at least {standard.min_sync_count} sync event(s)")
        if standard.min_photo_count:
            print(f"  required: at least {standard.min_photo_count} photo event(s)")
        if standard.manual_note:
            print(f"  manual note: {standard.manual_note}")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default=os.environ.get("EMILY_PORT"))
    parser.add_argument("--west", default="/Users/links/zephyrproject/.venv/bin/west")
    parser.add_argument("--west-root", type=Path, default=WEST_ROOT)
    parser.add_argument("--build-root", type=Path, default=Path("/private/tmp"))
    parser.add_argument("--board", default="xiao_esp32s3_sense/esp32s3/procpu")
    parser.add_argument("--shield", default="xiao_esp32s3_sense_expansion_board")
    parser.add_argument("--flash-baud", type=int, default=921600)
    parser.add_argument("--monitor-baud", type=int, default=115200)
    parser.add_argument(
        "--wifi-interface",
        default=os.environ.get("EMILY_WIFI_IFACE"),
        help=(
            "Optional host Wi-Fi interface to auto-connect to EmilyTest for "
            "sample 04. Omit by default so the runner never changes the "
            "computer's Wi-Fi network."
        ),
    )
    parser.add_argument(
        "--assume-softap-connected",
        action="store_true",
        help=(
            "Run sample 04 host HTTP download without changing Wi-Fi. Use this "
            "only after manually connecting the host to EmilyTest."
        ),
    )
    parser.add_argument("--samples", default="01,02,03,04,05,06")
    parser.add_argument(
        "--camera-mode",
        choices=("ov3660-no-driver", "zephyr"),
        default="ov3660-no-driver",
        help=(
            "Camera build mode. ov3660-no-driver probes OV3660 over SCCB/I2C "
            "and skips frame capture. Use zephyr after adding a real OV3660 "
            "Zephyr video driver."
        ),
    )
    parser.add_argument(
        "--extra-overlay",
        type=Path,
        action="append",
        default=[],
        help="Additional devicetree overlay path to pass through DTC_OVERLAY_FILE.",
    )
    parser.add_argument(
        "--extra-conf",
        type=Path,
        action="append",
        default=[],
        help="Additional Kconfig fragment path to pass through EXTRA_CONF_FILE.",
    )
    parser.add_argument(
        "--reset-before-monitor",
        action="store_true",
        help="Pulse RTS after opening the serial monitor. Off by default to avoid losing early logs.",
    )
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--skip-flash", action="store_true")
    parser.add_argument("--list-standards", action="store_true")
    parser.add_argument("--run-dir", type=Path, default=None)
    return parser.parse_args()


def main() -> int:
    args = parse_args()

    if args.list_standards:
        print_standards()
        return 0

    if not args.port:
        args.port = discover_port()

    sample_ids = [item.strip() for item in args.samples.split(",") if item.strip()]
    unknown = [sample_id for sample_id in sample_ids if sample_id not in STANDARDS]
    if unknown:
        raise SystemExit(f"Unknown sample id(s): {', '.join(unknown)}")

    stamp = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    run_dir = args.run_dir or (ROOT / "samples" / "validation_runs" / stamp)
    run_dir.mkdir(parents=True, exist_ok=True)

    results: list[dict[str, object]] = []
    for sample_id in sample_ids:
        standard = STANDARDS[sample_id]
        print(f"\n=== Running sample {sample_id}: {standard.title} ===", flush=True)
        try:
            result = run_one(args, standard, run_dir)
        except Exception as exc:
            result = {
                "sample_id": standard.sample_id,
                "title": standard.title,
                "path": standard.path,
                "status": "FAIL",
                "failures": [str(exc)],
                "warnings": [standard.manual_note] if standard.manual_note else [],
                "network": None,
                "log_path": "",
                "started_utc": "",
                "finished_utc": dt.datetime.now(dt.UTC).isoformat(),
                "duration_s": 0,
            }
        results.append(result)
        print(f"sample {sample_id}: {result['status']}", flush=True)

    md_path, json_path = write_report(run_dir, results)
    print(f"\nReport: {md_path}")
    print(f"JSON:   {json_path}")

    return 1 if any(result["status"] != "PASS" for result in results) else 0


if __name__ == "__main__":
    raise SystemExit(main())
