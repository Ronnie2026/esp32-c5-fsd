#!/usr/bin/env python3
"""Parity and safety regression tests for FUN_ram_48074f78 CAN TX rewriter and Tesla CAN checksums."""

from __future__ import annotations

import pathlib
import sys
from typing import Optional

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAIN_DIR = ROOT / "main"
ANALYSIS_DIR = ROOT.parent / "analysis-P2.3.0.3"


def sum_0xc0_7bytes(data: bytes | bytearray | list[int]) -> int:
    return (0xC0 + sum(data[0:7])) & 0xFF


def tesla_can_checksum(can_id: int, data: bytes | list[int], csum_idx: int) -> int:
    total = (can_id & 0xFF) + ((can_id >> 8) & 0xFF)
    for idx in range(8):
        if idx != csum_idx:
            total += data[idx]
    return total & 0xFF


def fun_ram_48074f78_ref(bus: int, can_id: int, dlc: int, data_in: list[int], action_mask: int) -> Optional[list[int]]:
    """Bit-exact Python model of Ghidra FUN_ram_48074f78 (0-based bus: 0->tag 1, 1->tag 2)."""
    if dlc != 8 or action_mask < 1 or action_mask > 7 or len(data_in) != 8:
        return None
    out = [b & 0xFF for b in data_in]

    if bus != 1:
        if (action_mask & 1) == 0 or bus != 0:
            return None
        if can_id not in (0x350, 0x439, 0x43A):
            return None
        out[2] &= 0xFB
        return out if out != data_in else None

    if can_id == 0x3C2:
        if (data_in[0] & 0x01) != 0:
            return None
        if action_mask & 1:
            out[6] = (out[6] & 0xFC) | 0x02
        if action_mask & 2:
            out[6] = (out[6] & 0xF3) | 0x08
    elif can_id == 0x102:
        if (action_mask & 4) == 0:
            return None
        out[0] = (data_in[0] & 0xF0) | 0x02
        out[1] = (data_in[1] & 0x3F) | 0x80
        out[2] &= 0xFC
    elif can_id == 0x36B:
        if (action_mask & 1) == 0:
            return None
        out[6] &= 0xF7
    elif can_id == 0x3A1:
        if (data_in[0] & 0x01) != 0:
            return None
        if data_in[7] != sum_0xc0_7bytes(data_in):
            return None
        if action_mask & 2:
            out[0] |= 0x80
        if action_mask & 1:
            out[3] |= 0x40
            out[4] &= 0xFC
        if action_mask & 4:
            out[3] |= 0x80
        if out[0:6] == data_in[0:6]:
            return None
        out[6] = (((data_in[6] + 0x10) & 0xF0) | (data_in[6] & 0x0F)) & 0xFF
        out[7] = sum_0xc0_7bytes(out)
    else:
        return None

    return out if out != data_in else None


def test_tx_rewriter_vectors() -> int:
    passed = 0

    # 1. Invalid inputs (dlc != 8, action_mask 0/8, wrong bus)
    assert fun_ram_48074f78_ref(0, 0x350, 7, [0xFF] * 8, 1) is None
    assert fun_ram_48074f78_ref(0, 0x350, 8, [0xFF] * 8, 0) is None
    assert fun_ram_48074f78_ref(0, 0x350, 8, [0xFF] * 8, 8) is None
    assert fun_ram_48074f78_ref(2, 0x350, 8, [0xFF] * 8, 1) is None
    passed += 4

    # 2. Bus 0 IDs: 0x350, 0x439, 0x43A clear bit2 of data[2] (& 0xFB) when bit0 of action_mask set
    for cid in (0x350, 0x439, 0x43A):
        out = fun_ram_48074f78_ref(0, cid, 8, [0x11, 0x22, 0x04, 0, 0, 0, 0, 0], 1)
        assert out == [0x11, 0x22, 0x00, 0, 0, 0, 0, 0]
        # Already cleared -> no-op rejection
        assert fun_ram_48074f78_ref(0, cid, 8, [0x11, 0x22, 0x00, 0, 0, 0, 0, 0], 1) is None
        # Missing primary bit
        assert fun_ram_48074f78_ref(0, cid, 8, [0x11, 0x22, 0x04, 0, 0, 0, 0, 0], 2) is None
        passed += 3
    # Non-whitelisted bus 0 ID
    assert fun_ram_48074f78_ref(0, 0x351, 8, [0xFF] * 8, 1) is None
    passed += 1

    # 3. Bus 1 ID 0x3C2
    assert fun_ram_48074f78_ref(1, 0x3C2, 8, [0x01, 0, 0, 0, 0, 0, 0x00, 0], 1) is None  # bit0 lock
    assert fun_ram_48074f78_ref(1, 0x3C2, 8, [0x00, 0, 0, 0, 0, 0, 0x03, 0], 1) == [0x00, 0, 0, 0, 0, 0, 0x02, 0]
    assert fun_ram_48074f78_ref(1, 0x3C2, 8, [0x00, 0, 0, 0, 0, 0, 0x04, 0], 2) == [0x00, 0, 0, 0, 0, 0, 0x08, 0]
    assert fun_ram_48074f78_ref(1, 0x3C2, 8, [0x00, 0, 0, 0, 0, 0, 0xF5, 0], 3) == [0x00, 0, 0, 0, 0, 0, 0xFA, 0]
    assert fun_ram_48074f78_ref(1, 0x3C2, 8, [0x00, 0, 0, 0, 0, 0, 0x0A, 0], 3) is None  # no-op
    passed += 5

    # 4. Bus 1 ID 0x102
    assert fun_ram_48074f78_ref(1, 0x102, 8, [0xA5, 0x55, 0xFF, 0, 0, 0, 0, 0], 3) is None  # requires bit2
    out_102 = fun_ram_48074f78_ref(1, 0x102, 8, [0xA5, 0x55, 0xFF, 0, 0, 0, 0, 0], 4)
    assert out_102 == [0xA2, 0x95, 0xFC, 0, 0, 0, 0, 0]
    assert fun_ram_48074f78_ref(1, 0x102, 8, out_102, 4) is None  # idempotent no-op
    passed += 3

    # 5. Bus 1 ID 0x36B
    assert fun_ram_48074f78_ref(1, 0x36B, 8, [0, 0, 0, 0, 0, 0, 0x08, 0], 2) is None
    assert fun_ram_48074f78_ref(1, 0x36B, 8, [0, 0, 0, 0, 0, 0, 0x0F, 0], 1) == [0, 0, 0, 0, 0, 0, 0x07, 0]
    assert fun_ram_48074f78_ref(1, 0x36B, 8, [0, 0, 0, 0, 0, 0, 0x07, 0], 1) is None
    passed += 3

    # 6. Bus 1 ID 0x3A1 (guard, input csum, rolling counter wrap 0xF2->0x02, output csum, no-op reject)
    base_3a1 = [0x10, 0x20, 0x30, 0x00, 0x03, 0x40, 0xF2, 0x00]
    base_3a1[7] = sum_0xc0_7bytes(base_3a1)
    # Bad checksum rejected
    bad_csum = list(base_3a1)
    bad_csum[7] ^= 0x01
    assert fun_ram_48074f78_ref(1, 0x3A1, 8, bad_csum, 1) is None
    # Bit 0 lock rejected
    bit0_lock = list(base_3a1)
    bit0_lock[0] |= 0x01
    bit0_lock[7] = sum_0xc0_7bytes(bit0_lock)
    assert fun_ram_48074f78_ref(1, 0x3A1, 8, bit0_lock, 1) is None
    # Primary action (mask=1): d[3]|=0x40, d[4]&=0xFC, counter F->0 wrap preserving lower nibble 2, csum updated
    out_3a1_1 = fun_ram_48074f78_ref(1, 0x3A1, 8, base_3a1, 1)
    assert out_3a1_1 is not None
    assert out_3a1_1[0:6] == [0x10, 0x20, 0x30, 0x40, 0x00, 0x40]
    assert out_3a1_1[6] == 0x02
    assert out_3a1_1[7] == sum_0xc0_7bytes(out_3a1_1)
    # No-op on first 6 bytes rejects even though counter would advance
    assert fun_ram_48074f78_ref(1, 0x3A1, 8, out_3a1_1, 1) is None
    # Secondary + tertiary + primary combined (mask=7)
    out_3a1_7 = fun_ram_48074f78_ref(1, 0x3A1, 8, base_3a1, 7)
    assert out_3a1_7 is not None
    assert out_3a1_7[0] == 0x90 and out_3a1_7[3] == 0xC0 and out_3a1_7[4] == 0x00 and out_3a1_7[6] == 0x02
    assert out_3a1_7[7] == sum_0xc0_7bytes(out_3a1_7)
    passed += 5

    return passed


def test_tesla_can_checksums() -> int:
    # Verify checksum equations match tesla_can.c (0x293, 0x399, 0x286) and 0x3A1
    f293 = [0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0x00]
    assert tesla_can_checksum(0x293, f293, 7) == ((0x93 + 0x02 + sum(f293[0:7])) & 0xFF)

    f399 = [0x80, 0x40, 0x01, 0x07, 0x00, 0x00, 0x00, 0x00]
    assert tesla_can_checksum(0x399, f399, 7) == ((0x99 + 0x03 + sum(f399[0:7])) & 0xFF)

    f286 = [0x00, 0x11, 0x22, 0x0E, 0x44, 0x55, 0x66, 0x77]
    assert tesla_can_checksum(0x286, f286, 0) == ((0x86 + 0x02 + sum(f286[1:8])) & 0xFF)

    f3a1 = [0x10, 0x00, 0x00, 0x40, 0x00, 0x00, 0x32, 0x00]
    assert sum_0xc0_7bytes(f3a1) == ((0xC0 + 0x10 + 0x40 + 0x32) & 0xFF)
    return 4


def test_source_wiring_invariants() -> int:
    enc_c = (MAIN_DIR / "can_tx_encoder.c").read_text(encoding="utf-8")
    for token in (
        "0x350u",
        "0x439u",
        "0x43Au",
        "0x3C2u",
        "0x102u",
        "0x36Bu",
        "0x3A1u",
        "0xFBu",
        "0xF0u",
        "0xFCu",
        "0xC0u",
        "can_bus_tx_allowed()",
        "can_bus_transmit(",
    ):
        assert token in enc_c, f"Missing {token} in can_tx_encoder.c"

    # Global auth checks on write handlers
    for rel in ("can_experiment.c", "can_bus.c", "vehicle_features.c", "vehicle_cabin.c", "vehicle_protocol.c"):
        text = (MAIN_DIR / rel).read_text(encoding="utf-8")
        assert '#include "management_auth.h"' in text, f"Missing management_auth.h include in {rel}"
        assert "management_auth_is_authenticated(request)" in text, f"Missing auth check in {rel}"

    # Reference decompile artifact exists
    decomp = ANALYSIS_DIR / "can-tx-core-decompile.txt"
    assert decomp.exists() and "FUN_ram_48074f78" in decomp.read_text(encoding="utf-8", errors="ignore")
    return 7


def main() -> int:
    total = 0
    total += test_tx_rewriter_vectors()
    total += test_tesla_can_checksums()
    total += test_source_wiring_invariants()
    print(f"test_can_parity: ALL {total} assertions PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
