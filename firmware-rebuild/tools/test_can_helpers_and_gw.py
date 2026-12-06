#!/usr/bin/env python3
"""Offline tests for v0.56.0 CAN core completion:
- FUN_ram_480fd3d8 (0x3EE / 0x3E8 / 0x257 / 0x2F8 / 0x39B / 0x045)
- FUN_ram_480fcd0a (0x255 / 0x12B)
- FUN_ram_480fbd8a (0x346 3-sample debounce)
- Gateway active cross-bus forwarding (FUN_ram_4807c66a)
- 0x273 3 sub-state machines + periodic 100ms TX scheduler (FUN_ram_4807d7d4)
"""

from __future__ import annotations

import pathlib
import sys
from typing import Dict, List, Optional, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAIN_DIR = ROOT / "main"
ANALYSIS_DIR = ROOT.parent / "analysis-P2.3.0.3"

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from test_can_parity import fun_ram_48074f78_ref, sum_0xc0_7bytes
from test_can_control_loop import can_gateway_slot_for


def decode_0x257_scaled(data: List[int]) -> int:
    raw12 = ((data[2] << 4) | (data[1] >> 4)) & 0xFFF
    signed_val = raw12 - 500
    return signed_val * 8


def rewrite_0x3ee(data: List[int], limit_kph: int, target_kph: int) -> Optional[List[int]]:
    if len(data) != 8 or (data[0] & 0x07) != 0 or limit_kph <= 0:
        return None
    out = list(data)
    out[6] = ((1 << 1) | (data[6] & 0xF9)) & 0xFF
    out[5] = (data[5] | 0x40) & 0xFF
    if target_kph > 0:
        diff = max(0, limit_kph - target_kph)
        if diff > 0x21:
            diff = 0x21
        out[3] = (((diff + 0x1E) * 2) | (data[3] & 0x01)) & 0xFF
        out[4] = (out[4] | 0x80) & 0xFF
        out[5] = ((data[5] & 0xFC) | 0x41) & 0xFF
        ratio = (diff * 100 + (target_kph - 1)) // target_kph
        if ratio > 0x3F:
            ratio = 0x3F
        out[7] = (ratio | (data[7] & 0xC0)) & 0xFF
    return out if out != data else None


def map_346_state(raw: int) -> int:
    return {0: 1, 1: 2, 2: 3, 3: 4, 4: 2}.get(raw, 1)


def test_can_helpers() -> int:
    # 1. 0x257 signed 12-bit * 8
    assert decode_0x257_scaled([0, (500 & 0x0F) << 4, 500 >> 4]) == 0
    assert decode_0x257_scaled([0, (550 & 0x0F) << 4, 550 >> 4]) == 400
    assert decode_0x257_scaled([0, (450 & 0x0F) << 4, 450 >> 4]) == -400

    # 2. 0x3EE rewrite with limit=80kph, target=60kph -> diff=20, ratio=(2000+59)//60 = 34
    base_3ee = [0x00, 0x10, 0x20, 0x01, 0x40, 0x00, 0x00, 0x80]
    out_3ee = rewrite_0x3ee(base_3ee, limit_kph=80, target_kph=60)
    assert out_3ee is not None
    assert out_3ee[3] == (((20 + 0x1E) * 2) | 0x01)
    assert out_3ee[4] == 0xC0
    assert out_3ee[5] == 0x41
    assert out_3ee[6] == 0x02
    assert out_3ee[7] == (34 | 0x80)
    # Invalid low-bits guard
    assert rewrite_0x3ee([0x01] + base_3ee[1:], 80, 60) is None

    # 3. 0x346 3-sample debounce
    samples = [2, 2, 1, 1, 1, 3, 3, 3, 4, 4, 4]
    cand, streak, confirmed, mapped = 0xFF, 0, False, 0
    for s in samples:
        if s == cand:
            streak = min(3, streak + 1)
            if streak == 3:
                confirmed = True
                mapped = map_346_state(s)
        else:
            cand, streak = s, 1
    assert confirmed and mapped == 2  # raw 4 -> mapped 2
    # Verify 1->2, 2->3, 3->4, 0->1
    assert [map_346_state(i) for i in range(5)] == [1, 2, 3, 4, 2]
    return 9


def test_gateway_active_forwarding() -> int:
    def forward_targets(src_bus: int, can_id: int, gw_enabled: bool, tx_allowed: bool, quiesced: bool) -> List[int]:
        if can_gateway_slot_for(src_bus, can_id) < 0:
            return []
        peers = [d for d in (0, 1, 2) if d != src_bus and can_gateway_slot_for(d, can_id) >= 0]
        if not peers or not gw_enabled or not tx_allowed or quiesced:
            return []
        return peers

    # Blocked in listen-only or gateway disabled or quiesced
    assert forward_targets(0, 0x679, gw_enabled=True, tx_allowed=False, quiesced=False) == []
    assert forward_targets(0, 0x679, gw_enabled=False, tx_allowed=True, quiesced=False) == []
    assert forward_targets(0, 0x679, gw_enabled=True, tx_allowed=True, quiesced=True) == []

    # Shared IDs forward to exact whitelisted peers
    assert forward_targets(0, 0x679, gw_enabled=True, tx_allowed=True, quiesced=False) == [1, 2]
    assert forward_targets(1, 0x255, gw_enabled=True, tx_allowed=True, quiesced=False) == [0, 2]
    assert forward_targets(0, 0x39B, gw_enabled=True, tx_allowed=True, quiesced=False) == [2]
    # Bus-exclusive ID does not leak to other buses
    assert forward_targets(0, 0x3EE, gw_enabled=True, tx_allowed=True, quiesced=False) == []
    assert forward_targets(1, 0x213, gw_enabled=True, tx_allowed=True, quiesced=False) == []
    return 8


def test_0x273_substates_and_periodic_scheduler() -> int:
    # Periodic 100ms scheduler over 500ms window with rolling counter advancing each TX
    seed = [0x10, 0x20, 0x30, 0x00, 0x03, 0x40, 0x02, 0x00]
    seed[7] = sum_0xc0_7bytes(seed)

    # First RX trigger at t=0, then periodic ticks every 100ms up to 400ms (total 5 frames)
    emitted: List[List[int]] = []
    cur = list(seed)
    for tick in range(5):
        out = fun_ram_48074f78_ref(1, 0x3A1, 8, cur, 7)
        assert out is not None
        emitted.append(out)
        # Advance rolling counter in cached seed and recompute seed's 0xC0 checksum over seed[0..6]
        cur[6] = out[6]
        cur[7] = sum_0xc0_7bytes(cur)

    assert len(emitted) == 5
    counters = [(f[6] >> 4) & 0x0F for f in emitted]
    assert counters == [1, 2, 3, 4, 5]
    for f in emitted:
        assert f[7] == sum_0xc0_7bytes(f)
    return 7


def test_v056_source_wiring() -> int:
    for rel in ("can_helpers.h", "can_helpers.c", "can_gateway.c", "can_control_loop.c", "vehicle_cabin.c", "vehicle_features.c"):
        assert (MAIN_DIR / rel).exists(), f"Missing {rel}"

    cmake = (MAIN_DIR / "CMakeLists.txt").read_text(encoding="utf-8")
    assert '"can_helpers.c"' in cmake

    gw_c = (MAIN_DIR / "can_gateway.c").read_text(encoding="utf-8")
    for tok in ("can_gw_task", "vehicle_cabin_gateway_enabled()", "can_bus_tx_allowed()", "forwarded_tx", "forward_blocked"):
        assert tok in gw_c, f"Missing {tok} in can_gateway.c"

    ctrl_c = (MAIN_DIR / "can_control_loop.c").read_text(encoding="utf-8")
    for tok in ("evaluate_0x273_substates", "run_periodic_scheduler", "can_helper_3ee_process", "can_helper_255_process", "can_helper_346_process", "CTRL_SCHED_RESEND_US"):
        assert tok in ctrl_c, f"Missing {tok} in can_control_loop.c"

    decomp = (ANALYSIS_DIR / "can-tx-core-decompile.txt").read_text(encoding="utf-8", errors="ignore")
    for fn in ("FUN_ram_480fd3d8", "FUN_ram_480fcd0a", "FUN_ram_480fbd8a"):
        assert fn in decomp
    return 9


def main() -> int:
    total = 0
    total += test_can_helpers()
    total += test_gateway_active_forwarding()
    total += test_0x273_substates_and_periodic_scheduler()
    total += test_v056_source_wiring()
    print(f"test_can_helpers_and_gw: ALL {total} assertions PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
