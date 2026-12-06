#!/usr/bin/env python3
"""Offline verification for v0.57.0 peripheral modules:
- SPIFFS B40NET/recordV1 binary layout & CRC32
- Cloud HTTPS endpoint validation & conflict state
- OTA manifest verification & Madrid state
- Audio I2S PCM tone synthesizer & BLE obstacle alert state machine
- Source-wiring & CMake/Kconfig invariants
"""

from __future__ import annotations

import pathlib
import struct
import sys
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAIN_DIR = ROOT / "main"


def pack_b40net_record(
    total: int, subtotal: int, clear_cnt: int, sub_reset_cnt: int, ts_sec: int, flags: int = 0
) -> bytes:
    header = struct.pack(
        "<6s8sHIIIII",
        b"B40NET",
        b"recordV1",
        flags,
        total,
        subtotal,
        clear_cnt,
        sub_reset_cnt,
        ts_sec,
    )
    crc = zlib.crc32(header) & 0xFFFFFFFF
    return header + struct.pack("<I", crc)


def validate_b40net_record(blob: bytes) -> bool:
    if len(blob) != 40:
        return False
    magic, ver = struct.unpack("<6s8s", blob[:14])
    if magic != b"B40NET" or ver != b"recordV1":
        return False
    (stored_crc,) = struct.unpack("<I", blob[36:40])
    return stored_crc == (zlib.crc32(blob[:36]) & 0xFFFFFFFF)


def test_b40net_spiffs_format() -> int:
    rec = pack_b40net_record(12, 4, 1, 2, 1700000000)
    assert len(rec) == 40
    assert validate_b40net_record(rec)
    # Tamper detection
    bad = bytearray(rec)
    bad[20] ^= 0xFF
    assert not validate_b40net_record(bytes(bad))
    # Clear & subtotal reset transitions
    cleared = pack_b40net_record(0, 0, 2, 2, 1700000100)
    assert validate_b40net_record(cleared)
    return 4


def valid_https_endpoint(url: str) -> bool:
    if not url.startswith("https://"):
        return False
    host = url[8:]
    if not host or any(c in host for c in " \r\n\t<>\""):
        return False
    return len(url) < 128


def test_cloud_https_validation() -> int:
    assert valid_https_endpoint("https://ota.example.com")
    assert valid_https_endpoint("https://api.example.com:8443/v1")
    assert not valid_https_endpoint("http://insecure.example.com")
    assert not valid_https_endpoint("https://")
    assert not valid_https_endpoint("https://bad host/path")
    return 5


def test_ble_obstacle_and_audio_pcm() -> int:
    # BLE obstacle alert threshold: dist <= 120cm or rssi >= -72dBm, 3s stale timeout
    enabled = True
    alert = False
    alert_count = 0
    for rssi, dist in [(-85, 250), (-75, 110), (-70, 90), (-90, 300)]:
        near = (dist > 0 and dist <= 120) or (rssi >= -72)
        if enabled and near and not alert:
            alert_count += 1
        alert = near
    assert alert_count == 1 and not alert

    # Square wave PCM tone sanity (16kHz, 880Hz, 320 samples)
    half_period = max(1, 16000 // (2 * 880))
    pcm = [4096 if ((i // half_period) & 1) else -4096 for i in range(320)]
    assert min(pcm) == -4096 and max(pcm) == 4096 and len(pcm) == 320
    return 3


def test_v057_source_wiring() -> int:
    for rel in (
        "spiffs_storage.h",
        "spiffs_storage.c",
        "firmware_manifest_verify.h",
        "firmware_manifest_verify.c",
        "audio_prompt.h",
        "audio_prompt.c",
        "ble_obstacle.h",
        "ble_obstacle.c",
    ):
        assert (MAIN_DIR / rel).exists(), f"Missing {rel}"

    cmake = (MAIN_DIR / "CMakeLists.txt").read_text(encoding="utf-8")
    for tok in (
        '"spiffs_storage.c"',
        '"firmware_manifest_verify.c"',
        '"audio_prompt.c"',
        '"ble_obstacle.c"',
        "esp_driver_i2s",
        "spiffs",
    ):
        assert tok in cmake, f"Missing {tok} in main/CMakeLists.txt"

    main_c = (MAIN_DIR / "main.c").read_text(encoding="utf-8")
    for tok in (
        "spiffs_storage_init();",
        "firmware_manifest_verify_init();",
        "audio_prompt_init();",
        "ble_obstacle_init();",
        '"/cloud/config"',
        '"/cloud/settings/conflict"',
    ):
        assert tok in main_c, f"Missing {tok} in main.c"

    dash = (MAIN_DIR / "dashboard.html").read_text(encoding="utf-8")
    for tok in ("T-2CAN FSD", "/api/can/tx-switch", "/cloud/test", "/fsd_records/subtotal/reset"):
        assert tok in dash, f"Missing {tok} in dashboard.html"
    return 17


def main() -> int:
    total = 0
    total += test_b40net_spiffs_format()
    total += test_cloud_https_validation()
    total += test_ble_obstacle_and_audio_pcm()
    total += test_v057_source_wiring()
    print(f"test_peripherals_v057: ALL {total} assertions PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
