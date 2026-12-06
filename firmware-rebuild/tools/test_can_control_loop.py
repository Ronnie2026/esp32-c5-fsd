#!/usr/bin/env python3
"""Offline closed-loop simulation and source-wiring tests for v0.55.0 core CAN control loop."""

from __future__ import annotations

import pathlib
import sys
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAIN_DIR = ROOT / "main"
ANALYSIS_DIR = ROOT.parent / "analysis-P2.3.0.3"

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from test_can_parity import fun_ram_48074f78_ref, sum_0xc0_7bytes


def can_gateway_slot_for(bus: int, can_id: int) -> int:
    """Bit-exact slot table from FUN_ram_4807c66a & main/can_gateway.c."""
    if bus == 0:
        return {
            0x679: 0,
            0x145: 1,
            0x255: 2,
            0x3EE: 3,
            0x3E8: 4,
            0x045: 5,
            0x2F8: 6,
            0x39B: 7,
        }.get(can_id, -1)
    if bus == 1:
        return {
            0x679: 0,
            0x145: 1,
            0x255: 2,
            0x213: 3,
            0x339: 6,
            0x284: 7,
        }.get(can_id, -1)
    if bus == 2:
        return {
            0x679: 0,
            0x145: 1,
            0x255: 2,
            0x399: 4,
            0x39B: 4,
            0x12B: 5,
        }.get(can_id, -1)
    return -1


@dataclass
class GwSlot:
    valid: bool = False
    last_frame_ts_us: int = 0
    last_accept_ms: int = 0


@dataclass
class GwBus:
    active: bool = False
    last_bus_ts_us: int = 0
    last_bus_ms: int = 0


class GatewayFilterSim:
    GW_WINDOW_MS = 2500
    GW_WINDOW_US = 2_500_000

    def __init__(self) -> None:
        self.slots = [[GwSlot() for _ in range(8)] for _ in range(3)]
        self.buses = [GwBus() for _ in range(3)]
        self.total_rx = 0
        self.whitelisted_rx = 0
        self.dropped_rx = 0
        self.stale_dropped = 0
        self.dup_dropped = 0
        self.bus_matched = [0, 0, 0]

    def on_rx(self, bus: int, can_id: int, ts_us: int, now_us: int, gen: int = 1) -> str:
        self.total_rx += 1
        slot_idx = can_gateway_slot_for(bus, can_id)
        if slot_idx < 0 or gen == 0:
            self.dropped_rx += 1
            return "drop_whitelist_or_gen"
        if (now_us - ts_us) > self.GW_WINDOW_US:
            self.stale_dropped += 1
            return "drop_stale"

        now_ms = now_us // 1000
        b = self.buses[bus]
        if b.active:
            if (now_ms - b.last_bus_ms) < self.GW_WINDOW_MS:
                if ts_us < b.last_bus_ts_us:
                    self.dup_dropped += 1
                    return "drop_bus_monotonic"
            else:
                b.active = False

        slot = self.slots[bus][slot_idx]
        accept = (
            (not slot.valid)
            or ((now_ms - slot.last_accept_ms) > self.GW_WINDOW_MS)
            or (ts_us > slot.last_frame_ts_us)
        )
        if not accept:
            self.dup_dropped += 1
            return "drop_dup"

        slot.valid = True
        slot.last_frame_ts_us = ts_us
        slot.last_accept_ms = now_ms
        b.active = True
        b.last_bus_ts_us = ts_us
        b.last_bus_ms = now_ms
        self.whitelisted_rx += 1
        self.bus_matched[bus] += 1
        return "accept"


@dataclass
class ControlLoopSim:
    tx_allowed: bool = False
    quiesced: bool = False
    bus_gens: Tuple[int, int, int] = (1, 1, 1)
    gear_valid: bool = False
    gear: int = 0
    gear_ts_us: int = 0
    das_count: int = 0
    das_last_ts_us: int = 0
    das_csum_ok: bool = False
    inhibit_until_us: int = 0

    assist_mode: int = 0
    fsd_auto_start: bool = False
    speed_target_enabled: bool = False
    rear_fog_enabled: bool = False
    das_hos: int = 0

    armed: bool = False
    session_epoch: int = 1
    tx_seq24: int = 0
    last_tx_token: int = 0
    rewritten_count: int = 0
    tx_submitted_count: int = 0
    tx_blocked_listen_only: int = 0
    tx_blocked_safety: int = 0
    feedback_flags: int = 0
    tx_log: List[Tuple[int, int, List[int], int]] = field(default_factory=list)

    def evaluate_precheck(self, now_us: int) -> str:
        if self.quiesced:
            return "quiesced"
        if not self.tx_allowed:
            return "tx_disabled_listen_only"
        if any(g == 0 for g in self.bus_gens):
            return "bus_offline"
        if self.inhibit_until_us > now_us:
            return "inhibit_cooldown"
        if (not self.gear_valid) or ((now_us - self.gear_ts_us) > 300_000):
            return "gear_stale"
        if self.gear != 4:
            return "not_in_drive"
        if self.das_count == 0 or ((now_us - self.das_last_ts_us) > 500_000):
            return "das_stale"
        if not self.das_csum_ok:
            return "das_bad_checksum"
        return "armed"

    def sync_precheck(self, now_us: int) -> Tuple[bool, str]:
        reason = self.evaluate_precheck(now_us)
        armed_now = reason == "armed"
        if self.armed and not armed_now:
            nxt = self.session_epoch + 1
            self.session_epoch = 1 if nxt == 0 else nxt
        self.armed = armed_now
        return armed_now, reason

    def compute_action_mask(self) -> int:
        mask = 0
        if self.fsd_auto_start or self.assist_mode != 0 or self.das_hos != 0:
            mask |= 0x01
        if self.speed_target_enabled or self.assist_mode >= 2:
            mask |= 0x02
        if self.rear_fog_enabled:
            mask |= 0x04
        return mask

    def step_frame(self, bus: int, can_id: int, data: List[int], now_us: int) -> Optional[List[int]]:
        if bus == 1 and len(data) == 8:
            if can_id == 0x229:
                nib = (data[1] >> 4) & 0x07
                if 1 <= nib <= 4:
                    self.feedback_flags |= 0x01
                return None
            if can_id == 0x249:
                if (data[2] & 0x0B) == 0x02:
                    self.feedback_flags |= 0x02
                return None
            if can_id == 0x3C2 and (data[0] & 0x03) == 0x01:
                if (data[1] & 0x30) == 0x20 or (data[5] & 0x30) != 0:
                    self.feedback_flags |= 0x04

        armed, reason = self.sync_precheck(now_us)
        mask = self.compute_action_mask()
        if mask == 0:
            return None
        out = fun_ram_48074f78_ref(bus, can_id, 8, data, mask)
        if out is None:
            return None

        self.rewritten_count += 1
        if not armed:
            if reason == "tx_disabled_listen_only":
                self.tx_blocked_listen_only += 1
            else:
                self.tx_blocked_safety += 1
            return None

        self.tx_seq24 = (self.tx_seq24 + 1) & 0xFFFFFF
        if self.tx_seq24 == 0:
            self.tx_seq24 = 1
        self.last_tx_token = (mask << 24) | self.tx_seq24
        self.tx_submitted_count += 1
        self.tx_log.append((bus, can_id, out, self.last_tx_token))
        return out


def test_gateway_24slot_filter() -> int:
    gw = GatewayFilterSim()
    t0 = 10_000_000  # 10s
    # Bus 0, 1, 2 valid slot IDs
    assert can_gateway_slot_for(0, 0x3E8) == 4
    assert can_gateway_slot_for(0, 0x39B) == 7
    assert can_gateway_slot_for(1, 0x213) == 3
    assert can_gateway_slot_for(2, 0x399) == 4 and can_gateway_slot_for(2, 0x39B) == 4
    assert can_gateway_slot_for(2, 0x12B) == 5
    assert can_gateway_slot_for(1, 0x999) == -1

    # Fresh whitelisted accept
    assert gw.on_rx(0, 0x679, t0, t0 + 1000) == "accept"
    # Same timestamp within 2500ms -> duplicate drop
    assert gw.on_rx(0, 0x679, t0, t0 + 2000) == "drop_dup"
    # Out-of-order earlier frame within bus monotonic 2500ms window -> drop
    assert gw.on_rx(0, 0x145, t0 - 500, t0 + 3000) == "drop_bus_monotonic"
    # Stale >2500ms delta between now and frame ts -> drop_stale
    assert gw.on_rx(1, 0x255, t0, t0 + 2_500_001) == "drop_stale"
    # Same slot >2500ms later re-accepted even with equal ts_us if fresh relative to now
    assert gw.on_rx(0, 0x679, t0 + 2_600_000, t0 + 2_601_000) == "accept"
    assert gw.whitelisted_rx == 2 and gw.dup_dropped == 2 and gw.stale_dropped == 1
    return 11


def test_precheck_state_machine() -> int:
    sim = ControlLoopSim()
    now = 50_000_000
    assert sim.sync_precheck(now) == (False, "tx_disabled_listen_only")

    sim.tx_allowed = True
    assert sim.sync_precheck(now) == (False, "gear_stale")

    sim.gear_valid = True
    sim.gear = 1  # Park
    sim.gear_ts_us = now - 50_000
    assert sim.sync_precheck(now) == (False, "not_in_drive")

    sim.gear = 4  # Drive
    sim.das_count = 1
    sim.das_last_ts_us = now - 100_000
    sim.das_csum_ok = False
    assert sim.sync_precheck(now) == (False, "das_bad_checksum")

    sim.das_csum_ok = True
    assert sim.sync_precheck(now) == (True, "armed")
    assert sim.session_epoch == 1

    # Gear goes stale (>300ms) -> disarms & bumps session_epoch
    assert sim.sync_precheck(now + 400_000) == (False, "gear_stale")
    assert sim.session_epoch == 2

    # Refresh gear + DAS, re-arm, then trigger 5000ms inhibit cooldown
    now2 = now + 500_000
    sim.gear_ts_us = now2
    sim.das_last_ts_us = now2
    assert sim.sync_precheck(now2) == (True, "armed")

    sim.inhibit_until_us = now2 + 5_000_000
    assert sim.sync_precheck(now2 + 1_000_000) == (False, "inhibit_cooldown")
    assert sim.session_epoch == 3

    # Cooldown expires with fresh gear & DAS -> re-arms
    now3 = now2 + 5_000_001
    sim.gear_ts_us = now3
    sim.das_last_ts_us = now3
    assert sim.sync_precheck(now3) == (True, "armed")

    # Quiesce / bus offline disarm immediately
    sim.quiesced = True
    assert sim.sync_precheck(now3 + 1000) == (False, "quiesced")
    sim.quiesced = False
    sim.bus_gens = (1, 0, 1)
    assert sim.sync_precheck(now3 + 2000) == (False, "bus_offline")
    return 12


def test_closed_loop_simulation() -> int:
    sim = ControlLoopSim()
    sim.fsd_auto_start = True
    sim.speed_target_enabled = True
    sim.rear_fog_enabled = True  # action_mask == 7
    sim.gear_valid = True
    sim.gear = 4
    sim.das_count = 1
    sim.das_csum_ok = True

    t = 100_000_000
    sim.gear_ts_us = t
    sim.das_last_ts_us = t

    # Phase 1: Default listen-only blocks TX while still exercising rewriter safely
    f3a1 = [0x10, 0x20, 0x30, 0x00, 0x03, 0x40, 0x02, 0x00]
    f3a1[7] = sum_0xc0_7bytes(f3a1)
    assert sim.step_frame(1, 0x3A1, list(f3a1), t) is None
    assert sim.rewritten_count == 1
    assert sim.tx_blocked_listen_only == 1
    assert sim.tx_submitted_count == 0

    # Phase 2: Enable runtime TX switch and run full multi-ID closed loop
    sim.tx_allowed = True

    # Feedback IDs (0x229, 0x249, 0x3C2 bit0=1 feedback path)
    sim.step_frame(1, 0x229, [0x00, 0x30, 0, 0, 0, 0, 0, 0], t + 10_000)
    sim.step_frame(1, 0x249, [0x00, 0x00, 0x02, 0, 0, 0, 0, 0], t + 20_000)
    assert (sim.feedback_flags & 0x03) == 0x03

    # Active TX rewrite set: Bus 0 (0x350, 0x439, 0x43A) & Bus 1 (0x3C2, 0x102, 0x36B)
    assert sim.step_frame(0, 0x350, [0, 0, 0x04, 0, 0, 0, 0, 0], t + 30_000) == [0, 0, 0x00, 0, 0, 0, 0, 0]
    assert sim.step_frame(0, 0x439, [0, 0, 0xFF, 0, 0, 0, 0, 0], t + 40_000) == [0, 0, 0xFB, 0, 0, 0, 0, 0]
    assert sim.step_frame(0, 0x43A, [0, 0, 0x04, 1, 2, 3, 4, 5], t + 50_000) == [0, 0, 0x00, 1, 2, 3, 4, 5]
    assert sim.step_frame(1, 0x3C2, [0x00, 0, 0, 0, 0, 0, 0x00, 0], t + 60_000) == [0x00, 0, 0, 0, 0, 0, 0x0A, 0]
    assert sim.step_frame(1, 0x102, [0xA5, 0x55, 0xFF, 0, 0, 0, 0, 0], t + 70_000) == [0xA2, 0x95, 0xFC, 0, 0, 0, 0, 0]
    assert sim.step_frame(1, 0x36B, [0, 0, 0, 0, 0, 0, 0xFF, 0], t + 80_000) == [0, 0, 0, 0, 0, 0, 0xF7, 0]

    # 16 consecutive 0x3A1 cycles verifying full 4-bit Rolling Counter wrap (0..15->0) + checksum
    expected_counters = [((n + 1) & 0x0F) for n in range(16)]
    observed_counters = []
    for step in range(16):
        now_step = t + 100_000 + step * 50_000
        sim.gear_ts_us = now_step
        sim.das_last_ts_us = now_step
        pkt = [0x10, 0x20, 0x30, 0x00, 0x03, 0x40, ((step & 0x0F) << 4) | 0x02, 0x00]
        pkt[7] = sum_0xc0_7bytes(pkt)
        out = sim.step_frame(1, 0x3A1, pkt, now_step)
        assert out is not None
        assert (out[6] & 0x0F) == 0x02
        assert out[7] == sum_0xc0_7bytes(out)
        observed_counters.append((out[6] >> 4) & 0x0F)

    assert observed_counters == expected_counters
    assert sim.tx_submitted_count == 22
    assert (sim.tx_seq24 & 0xFFFFFF) == 22
    assert (sim.last_tx_token >> 24) == 7
    return 12


def test_v055_source_wiring() -> int:
    can_bus_c = (MAIN_DIR / "can_bus.c").read_text(encoding="utf-8")
    assert "#define MAX_RX_TAPS 8" in can_bus_c

    gw_c = (MAIN_DIR / "can_gateway.c").read_text(encoding="utf-8")
    for token in ("can_gateway_slot_for", "GW_WINDOW_MS", "stale_dropped", "dup_dropped"):
        assert token in gw_c

    ctrl_c = (MAIN_DIR / "can_control_loop.c").read_text(encoding="utf-8")
    for token in (
        "xQueueSendFromISR",
        "can_tx_rewrite_frame(",
        "can_tx_submit_rewritten(",
        "can_bus_tx_allowed()",
        "can_bus_is_quiesced()",
        "CTRL_GEAR_STALE_US",
        "CTRL_DAS_STALE_US",
    ):
        assert token in ctrl_c

    main_c = (MAIN_DIR / "main.c").read_text(encoding="utf-8")
    assert '#include "can_control_loop.h"' in main_c
    assert "can_control_loop_init();" in main_c

    decomp = (ANALYSIS_DIR / "can-tx-core-decompile.txt").read_text(encoding="utf-8", errors="ignore")
    assert "FUN_ram_4807c66a" in decomp and "FUN_ram_4811d176" in decomp
    return 6


def main() -> int:
    total = 0
    total += test_gateway_24slot_filter()
    total += test_precheck_state_machine()
    total += test_closed_loop_simulation()
    total += test_v055_source_wiring()
    print(f"test_can_control_loop: ALL {total} assertions PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
