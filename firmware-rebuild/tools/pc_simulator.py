#!/usr/bin/env python3
"""Local PC HTTP + CAN Debug Simulator for ESP32-P4 Firmware Rebuild (0.47.1).

Serves main/dashboard.html at GET / and emulates all 0.47.1 HTTP/CAN/Wi-Fi/OTA
API endpoints in memory, plus a /sim debug & CAN frame injection console.
"""

from __future__ import annotations

import argparse
import csv
import io
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any
from urllib.parse import parse_qs, urlparse

BASE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DASHBOARD_HTML_PATH = os.path.join(BASE_DIR, "main", "dashboard.html")

PIN_LAYOUTS = {
    "A": {
        "name": "A",
        "label": "Layout A (Default)",
        "buses": [
            {"bus": 0, "name": "VEH_CAN", "tx": 2, "rx": 3},
            {"bus": 1, "name": "CH_CAN", "tx": 4, "rx": 5},
            {"bus": 2, "name": "AP_CAN", "tx": 26, "rx": 27},
        ],
    },
    "B": {
        "name": "B",
        "label": "Layout B (Alt 1)",
        "buses": [
            {"bus": 0, "name": "VEH_CAN", "tx": 3, "rx": 2},
            {"bus": 1, "name": "CH_CAN", "tx": 50, "rx": 49},
            {"bus": 2, "name": "AP_CAN", "tx": 31, "rx": 30},
        ],
    },
    "C": {
        "name": "C",
        "label": "Layout C (Alt 2)",
        "buses": [
            {"bus": 0, "name": "VEH_CAN", "tx": 22, "rx": 23},
            {"bus": 1, "name": "CH_CAN", "tx": 27, "rx": 32},
            {"bus": 2, "name": "AP_CAN", "tx": 33, "rx": 46},
        ],
    },
}

SIM_HTML = """<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32-P4 PC Simulator Console</title>
<style>
  :root { color-scheme: dark; --bg:#0e1116; --card:#161b22; --bd:#30363d; --fg:#e6edf3; --muted:#8b949e; --acc:#2f81f7; --ok:#3fb950; --warn:#d29922; }
  body { margin:0; font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif; background:var(--bg); color:var(--fg); padding:20px; }
  .wrap { max-width:1100px; margin:0 auto; display:grid; gap:16px; }
  .top { display:flex; flex-wrap:wrap; justify-content:space-between; align-items:center; gap:12px; }
  .btn { background:var(--acc); color:#fff; border:0; border-radius:8px; padding:8px 14px; cursor:pointer; font-weight:600; text-decoration:none; display:inline-block; }
  .btn.sec { background:#21262d; border:1px solid var(--bd); }
  .grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(300px,1fr)); gap:16px; }
  .card { background:var(--card); border:1px solid var(--bd); border-radius:12px; padding:16px; }
  h1,h2 { margin:0 0 10px 0; }
  h2 { font-size:16px; color:#c9d1d9; }
  .row { display:flex; flex-wrap:wrap; gap:8px; margin-bottom:10px; align-items:center; }
  label { font-size:13px; color:var(--muted); }
  input, select { background:#0d1117; color:var(--fg); border:1px solid var(--bd); border-radius:6px; padding:6px 8px; }
  pre { background:#0d1117; border:1px solid var(--bd); border-radius:8px; padding:12px; overflow:auto; max-height:360px; font-size:12px; margin:0; }
  .tag { font-size:12px; padding:2px 8px; border-radius:999px; background:rgba(63,185,80,.15); color:var(--ok); border:1px solid rgba(63,185,80,.4); }
</style>
</head>
<body>
<div class="wrap">
  <div class="top">
    <div>
      <h1>ESP32-P4 PC 调试模拟器 <span class="tag">v0.47.1 Simulator</span></h1>
      <div style="color:var(--muted);font-size:13px">无硬件安全调试环境：模拟 Web UI、CAN 总线帧注入、遥测解码、录制与配置接口</div>
    </div>
    <div class="row">
      <a class="btn" href="/" target="_blank">打开主控界面 (/)</a>
      <button class="btn sec" onclick="refreshState()">刷新状态</button>
    </div>
  </div>

  <div class="grid">
    <div class="card">
      <h2>CAN 遥测注入 (Tesla IDs)</h2>
      <div class="row">
        <label>档位 (0x118):</label>
        <button class="btn sec" onclick="inject('gear','P')">P</button>
        <button class="btn sec" onclick="inject('gear','R')">R</button>
        <button class="btn sec" onclick="inject('gear','N')">N</button>
        <button class="btn sec" onclick="inject('gear','D')">D</button>
      </div>
      <div class="row">
        <label>AP 状态 (0x399):</label>
        <button class="btn sec" onclick="inject('ap_state',0)">Off</button>
        <button class="btn sec" onclick="inject('ap_state',2)">TACC</button>
        <button class="btn sec" onclick="inject('ap_state',3)">Autosteer</button>
        <button class="btn sec" onclick="inject('ap_state',4)">FSD</button>
      </div>
      <div class="row">
        <label>车速 km/h (0x31A):</label>
        <input id="spd" type="number" value="65" min="0" max="260" style="width:80px">
        <button class="btn" onclick="inject('speed_kph', Number(document.getElementById('spd').value))">注入车速</button>
      </div>
      <div class="row">
        <label>自定义帧 ID / DLC:</label>
        <input id="cid" value="0x3F5" style="width:80px">
        <input id="cdata" value="0102030405060708" style="width:160px">
        <button class="btn sec" onclick="injectFrame()">注入帧</button>
      </div>
    </div>

    <div class="card">
      <h2>模拟硬件/网络开关</h2>
      <div class="row">
        <label>PIN 布局:</label>
        <button class="btn sec" onclick="setPinLayout('A')">Layout A</button>
        <button class="btn sec" onclick="setPinLayout('B')">Layout B</button>
        <button class="btn sec" onclick="setPinLayout('C')">Layout C</button>
      </div>
      <div class="row">
        <label>录制状态:</label>
        <button class="btn sec" onclick="postApi('/rec_start')">开始录制</button>
        <button class="btn sec" onclick="postApi('/rec_stop')">停止录制</button>
        <a class="btn sec" href="/rec_download">下载 CSV</a>
      </div>
      <div class="row">
        <label>Wi-Fi STA:</label>
        <button class="btn sec" onclick="inject('wifi_connected', true)">模拟已连网</button>
        <button class="btn sec" onclick="inject('wifi_connected', false)">模拟断开</button>
      </div>
    </div>
  </div>

  <div class="card">
    <h2>实时遥测与系统状态 (/api/can/telemetry + /sim/state)</h2>
    <pre id="out">加载中...</pre>
  </div>
</div>
<script>
async function refreshState() {
  const [tel, sim] = await Promise.all([
    fetch('/api/can/telemetry').then(r => r.json()),
    fetch('/sim/state').then(r => r.json())
  ]);
  document.getElementById('out').textContent = JSON.stringify({ telemetry: tel, simulator: sim }, null, 2);
}
async function inject(key, value) {
  await fetch('/sim/inject', { method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify({[key]: value}) });
  refreshState();
}
async function injectFrame() {
  const id = document.getElementById('cid').value.trim();
  const data = document.getElementById('cdata').value.trim();
  await fetch('/sim/inject', { method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify({frame: {id, data, bus:0}}) });
  refreshState();
}
async function setPinLayout(layout) {
  await fetch('/can_pin_layout', { method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify({layout}) });
  refreshState();
}
async function postApi(path) {
  await fetch(path, { method:'POST', headers:{'Content-Type':'application/json'}, body:'{}' });
  refreshState();
}
refreshState();
setInterval(refreshState, 2500);
</script>
</body>
</html>
"""


class SimulatorState:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.start_time = time.time()
        self.request_count = 0
        self.onboarding_completed = True
        self.pin_layout = "A"
        self.can_tx_allowed = False
        self.factory_reset_count = 0

        self.wifi = {
            "apRunning": True,
            "apSsid": "P4-Sim-AP",
            "apChannel": 6,
            "apClients": 1,
            "apAutoOffEnabled": False,
            "apDisableInSec": 0,
            "apRestartPending": False,
            "apDefaultPasswordAvailable": True,
            "connectionState": "online",
            "connected": True,
            "connectedSsid": "SimHomeWiFi",
            "savedSsid": "SimHomeWiFi",
            "ip": "192.168.1.123",
            "staBand": "5g",
            "staChannel": 36,
            "rssi": -54,
            "connectAttempts": 1,
            "disconnectEvents": 0,
            "applyFailed": False,
            "configurationState": "stored",
            "scanState": "idle",
            "networks": [
                {"ssid": "SimHomeWiFi", "rssi": -54, "secure": True},
                {"ssid": "TeslaGarage", "rssi": -66, "secure": True},
                {"ssid": "PhoneHotspot", "rssi": -71, "secure": True},
            ],
        }

        self.ota = {
            "active_slot": "ota_0",
            "next_slot": "ota_1",
            "version": "0.47.1",
            "state": "idle",
            "progress": 0,
            "online_latest": "0.47.1",
            "online_status": "up_to_date",
            "madrid_enabled": False,
        }

        self.recorder = {
            "recording": False,
            "frames": [
                {"ts_ms": 1000, "bus": 0, "id": "0x118", "dlc": 8, "data": "0000000001000000"},
                {"ts_ms": 1020, "bus": 0, "id": "0x31A", "dlc": 8, "data": "0000410000000000"},
                {"ts_ms": 1040, "bus": 2, "id": "0x399", "dlc": 8, "data": "0300000000000000"},
                {"ts_ms": 1060, "bus": 1, "id": "0x3F5", "dlc": 8, "data": "0000000000000000"},
            ],
            "capacity": 32768,
        }

        self.telemetry = {
            "gear": "P",
            "speed_kph": 0.0,
            "ap_state": 0,
            "steering_deg": 0.0,
            "brake_pressed": False,
            "rear_fog": False,
            "torque_nm": 0.0,
            "ids": {
                "0x118": {"name": "DI_systemStatus", "gear": "P", "rx_count": 124},
                "0x31A": {"name": "UI_speed", "speed_kph": 0.0, "rx_count": 98},
                "0x399": {"name": "DAS_status", "ap_state": 0, "rx_count": 87},
                "0x3F5": {"name": "VCFRONT_lighting", "doors_open": 0, "rx_count": 64},
                "0x3FD": {"name": "VCLEFT_status", "rx_count": 51},
                "0x273": {"name": "EPAS_sysStatus", "torque_nm": 0.0, "rx_count": 110},
                "0x3C2": {"name": "VCFRONT_vehicleStatus", "rx_count": 43},
                "0x286": {"name": "BMS_hvStatus", "soc_pct": 78.5, "rx_count": 32},
            },
        }

        self.configs: dict[str, dict[str, Any]] = {
            "vehicle_protocol": {
                "ok": True,
                "formatVersion": 4,
                "automatic": True,
                "revision": 1,
                "pendingReboot": False,
                "pendingApply": False,
                "busy": False,
                "persistence": "stored",
                "architecture": 1,
                "hardware": 3,
                "fsd": 13,
                "activation": 1,
                "activationCount": 1,
                "cachedActivationCount": 1,
                "resolvedActivationCount": 1,
                "gear": 1,
                "turn": 1,
                "lighting": 1,
                "cachedArchitecture": {"value": 1, "source": "config", "conflict": False},
                "active": {"architecture": 1, "hardware": 3, "fsd": 13, "activation": 1, "gear": 1, "turn": 1, "lighting": 1},
                "resolved": {
                    "architecture": {"value": 1, "source": "config", "conflict": False},
                    "hardware": {"value": 3, "source": "config", "conflict": False},
                    "fsd": {"value": 13, "source": "config", "conflict": False},
                    "activation": {"value": 1, "source": "config", "conflict": False},
                    "gear": {"value": 1, "source": "config", "conflict": False},
                    "turn": {"value": 1, "source": "config", "conflict": False},
                    "lighting": {"value": 1, "source": "config", "conflict": False},
                },
            },
            "assist_mode": {"ok": True, "mode": "standard", "hands_on_assist": True},
            "v14_activation": {"ok": True, "mode": "double_pull", "auto_engage": False},
            "fsd_activation": {"ok": True, "enabled": True, "auto_start": False, "confirm_chime": True},
            "speed_target": {"ok": True, "offset_kph": 5, "max_kph": 130, "percent_offset": 0},
            "rear_fog": {"ok": True, "enabled": False, "auto_rain": False, "runtime_on": False},
            "ap_features": {"ok": True, "nag_reduction": True, "auto_lane_change": True, "blindspot_chime": True},
            "ambient": {"ok": True, "enabled": True, "brightness": 75, "color": "#2f81f7", "mode": "sync"},
            "seat_scenes": {
                "ok": True,
                "enabled": False,
                "revision": 1,
                "occupiedSlot": 5,
                "emptySlot": 6,
                "persistence": "stored",
                "active_scene": "comfort",
                "driver_easy_entry": True,
            },
            "voice": {"ok": True, "enabled": True, "volume": 65, "language": "zh-CN", "i2sReady": False, "playedCount": 0},
            "ble_obstacle": {"ok": True, "enabled": True, "threshold_cm": 60, "alertActive": False, "detectCount": 0, "alertCount": 0},
            "uss_radar": {
                "ok": True,
                "revision": 1,
                "gearUssDistancePreset": 1,
                "gearUssSdiBlockMax": 100,
                "gearUssSdiCautionMax": 150,
                "gearUssMinValidSdi": 5,
                "gearUssRadarBlockMaxRaw": 100,
            },
            "vin_broadcast": {"ok": True, "enabled": False, "vin": "LRW3E7FS0NC000000"},
            "gateway": {"ok": True, "generation": 1, "configurationState": "stored", "enabled": True, "bridge_enabled": True, "filter_mode": "whitelist", "tx_guard": True},
            "general": {"ok": True, "generation": 1, "configurationState": "stored", "enabled": True, "device_name": "ESP32-P4-Sim", "log_level": "INFO", "sim_mode": True},
        }

        self.driver_profiles = [
            {"id": 1, "name": "Default Driver", "seat_scene": "comfort", "speed_offset": 5},
            {"id": 2, "name": "Highway", "seat_scene": "sport", "speed_offset": 10},
        ]

        self.can_experiment = {
            "listening": False,
            "running": False,
            "source_confirmed": False,
            "validated": False,
            "target_bus": 0,
            "presets": [
                {"id": "preset_1", "name": "Test 0x3F5 Read", "bus": 0, "can_id": "0x3F5", "dlc": 8, "data": "0000000000000000"}
            ],
        }


SIM = SimulatorState()


class SimulatorHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: Any) -> None:
        # Keep daemon output clean and concise
        return

    def _read_json_body(self) -> dict[str, Any]:
        length = int(self.headers.get("Content-Length", "0") or "0")
        if length <= 0:
            return {}
        raw = self.rfile.read(length)
        if not raw:
            return {}
        try:
            parsed = json.loads(raw.decode("utf-8", errors="replace"))
            return parsed if isinstance(parsed, dict) else {"value": parsed}
        except json.JSONDecodeError:
            # Handle form-urlencoded payloads if any UI endpoint sends them
            qs = parse_qs(raw.decode("utf-8", errors="replace"))
            return {k: (v[0] if len(v) == 1 else v) for k, v in qs.items()}

    def _send_bytes(self, status: int, content_type: str, body: bytes, extra_headers: dict[str, str] | None = None) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def _send_json(self, status: int, payload: Any) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self._send_bytes(status, "application/json; charset=utf-8", body)

    def _send_html(self, status: int, html: str) -> None:
        self._send_bytes(status, "text/html; charset=utf-8", html.encode("utf-8"))

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path

        with SIM.lock:
            SIM.request_count += 1
            uptime_s = int(time.time() - SIM.start_time)

        if path == "/" or path == "/index.html":
            if os.path.exists(DASHBOARD_HTML_PATH):
                with open(DASHBOARD_HTML_PATH, "r", encoding="utf-8", errors="replace") as f:
                    self._send_html(200, f.read())
            else:
                self._send_html(404, "<h1>dashboard.html not found</h1>")
            return

        if path == "/sim":
            self._send_html(200, SIM_HTML)
            return

        if path == "/sim/state":
            with SIM.lock:
                self._send_json(
                    200,
                    {
                        "uptime_s": uptime_s,
                        "requests": SIM.request_count,
                        "pin_layout": SIM.pin_layout,
                        "wifi": SIM.wifi,
                        "ota": SIM.ota,
                        "recorder_count": len(SIM.recorder["frames"]),
                        "recording": SIM.recorder["recording"],
                    },
                )
            return

        if path == "/online/connectivity_check.txt":
            self._send_bytes(200, "text/plain; charset=utf-8", b"OK\n")
            return

        if path == "/online/status.html":
            self._send_html(200, "<html><body><h1>Online Simulator OK</h1></body></html>")
            return

        with SIM.lock:
            if path == "/status_fast":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "firmwareVersion": SIM.ota["version"],
                        "uptime": uptime_s,
                        "tempValid": 1,
                        "tempLevel": 0,
                        "chipTempCx10": 415,
                        "gear": SIM.telemetry["gear"],
                        "speed_kph": SIM.telemetry["speed_kph"],
                        "ap_state": SIM.telemetry["ap_state"],
                        "wifi_connected": SIM.wifi["connected"],
                        "sim_mode": True,
                    },
                )
                return

            if path == "/health":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "status": "healthy",
                        "level": 0,
                        "rawLevel": 0,
                        "reasonText": "正常",
                        "tempValid": 1,
                        "tempLevel": 0,
                        "chipTempCx10": 415,
                        "free_heap": 412000,
                        "free_psram": 30400000,
                        "uptime_s": uptime_s,
                        "sim_mode": True,
                    },
                )
                return

            if path in ("/system_status", "/status", "/runtime_status"):
                self._send_json(
                    200,
                    {
                        "firmwareVersion": SIM.ota["version"],
                        "uptime": uptime_s,
                        "device": {
                            "chipModel": "ESP32-P4 (PC Sim)",
                            "chipRevision": "v1.0",
                            "appElfSha256": "a" * 64,
                            "bootSessionId": "0123456789abcdef",
                        },
                        "reset": {
                            "reason": "SW_CPU_RESET",
                            "code": 3,
                            "rawCpu0Reason": "SW_CPU",
                            "rawCpu1Reason": "SW_CPU",
                        },
                        "rebootHistory": {
                            "sessions": [
                                {
                                    "bootSequence": 1,
                                    "terminationKnown": True,
                                    "terminatedBy": {"reason": "POWERON_RESET"},
                                    "estimatedUptimeMs": 1200000,
                                }
                            ]
                        },
                        "temperature": {
                            "valid": True,
                            "currentCx10": 415,
                            "minCx10": 380,
                            "maxCx10": 442,
                        },
                        "cpu": {
                            "activeCoreCount": 2,
                            "warmingUp": False,
                            "valid": True,
                            "core0Tenths": 125,
                            "core1Tenths": 84,
                            "taskCount": 14,
                        },
                        "loops": {
                            "web": {
                                "lastHandleUs": 320,
                                "maxHandleUs": 1450,
                            }
                        },
                        "memory": {
                            "heap": {"free": 380000, "total": 512000, "minimum": 350000, "largest": 240000},
                            "internal": {
                                "free": 260000,
                                "total": 400000,
                                "minimum": 240000,
                                "largest": 180000,
                                "dmaFree": 128000,
                                "dmaMinimum": 110000,
                                "dmaLargest": 96000,
                            },
                            "psram": {
                                "present": True,
                                "free": 30400000,
                                "total": 33554432,
                                "minimum": 29800000,
                                "largest": 28000000,
                            },
                            "networkFault": {
                                "hostedTransport": {
                                    "available": True,
                                    "state": "up",
                                    "failureCount": 0,
                                    "previous": {"valid": False},
                                }
                            },
                        },
                        "temperature": {"valid": True, "currentCx10": 415, "minCx10": 380, "maxCx10": 430},
                        "active_slot": SIM.ota["active_slot"],
                        "pin_layout": SIM.pin_layout,
                        "can_ready": True,
                        "recording": SIM.recorder["recording"],
                        "recorded_frames": len(SIM.recorder["frames"]),
                        "sim_mode": True,
                    },
                )
                return

            if path == "/web_metrics":
                self._send_json(200, {"requests": SIM.request_count, "errors": 0, "avg_ms": 1.2})
                return

            if path == "/coredump/info":
                self._send_json(200, {"present": False, "size": 0, "sim_mode": True})
                return

            if path == "/onboarding/status":
                self._send_json(200, {"ok": True, "completed": SIM.onboarding_completed, "choice": "later", "wifi_connected": True})
                return

            if path == "/auth/status":
                self._send_json(200, {"ok": True, "authenticated": True, "authRequired": False})
                return

            if path == "/api/auth/settings":
                self._send_json(200, {"ok": True, "enabled": False, "persistence": "default"})
                return

            if path == "/factory-reset/status":
                self._send_json(200, {"in_progress": False, "count": SIM.factory_reset_count})
                return

            if path == "/ota/status":
                self._send_json(200, SIM.ota)
                return

            if path == "/ota/slot":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "supported": True,
                        "available": False,
                        "busy": False,
                        "online": True,
                        "version": "0.58.0",
                        "address": 0x610000,
                        "image_sha256": "",
                        "madridPreinstalled": False,
                        "madridState": "not_preinstalled",
                        "active_slot": SIM.ota["active_slot"],
                        "next_slot": SIM.ota["next_slot"],
                    },
                )
                return

            if path == "/ota/online/status":
                qs = parse_qs(parsed.query)
                fam = qs.get("family", ["p4"])[0]
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "family": fam,
                        "online": True,
                        "supported": True,
                        "madridSupported": True,
                        "madridPreinstalled": False,
                        "madridState": "not_preinstalled",
                        "current": SIM.ota["version"],
                        "currentVersion": "P2.3.0.3",
                        "buildVersion": "0.58.0",
                        "latest": SIM.ota["online_latest"],
                        "latestValid": False,
                        "busy": False,
                        "installing": False,
                        "resourceBusy": False,
                        "status": SIM.ota["online_status"],
                        "state": "idle",
                        "madrid_enabled": True,
                    },
                )
                return

            if path == "/wifi/status":
                self._send_json(200, SIM.wifi)
                return

            if path == "/can_pin_layout":
                self._send_json(
                    200,
                    {
                        "active": SIM.pin_layout,
                        "layouts": PIN_LAYOUTS,
                    },
                )
                return

            if path == "/can_diag":
                self._send_json(
                    200,
                    {
                        "layout": SIM.pin_layout,
                        "buses": [
                            {"bus": 0, "name": "VEH_CAN", "state": "RUNNING", "rx": 1420, "tx": 0, "err": 0, "bitrate": 500000},
                            {"bus": 1, "name": "CH_CAN", "state": "RUNNING", "rx": 880, "tx": 0, "err": 0, "bitrate": 500000},
                            {"bus": 2, "name": "AP_CAN", "state": "LISTEN_ONLY", "rx": 650, "tx": 0, "err": 0, "bitrate": 500000},
                        ],
                    },
                )
                return

            if path == "/can_hot_ids":
                hot = [
                    {"id": cid, "name": info["name"], "count": info["rx_count"], "hz": 50}
                    for cid, info in SIM.telemetry["ids"].items()
                ]
                self._send_json(200, {"hot_ids": hot})
                return

            if path == "/rec_status":
                self._send_json(
                    200,
                    {
                        "recording": SIM.recorder["recording"],
                        "frames": len(SIM.recorder["frames"]),
                        "capacity": SIM.recorder["capacity"],
                    },
                )
                return

            if path == "/rec_download":
                buf = io.StringIO()
                writer = csv.writer(buf)
                writer.writerow(["ts_ms", "bus", "id", "dlc", "data"])
                for fr in SIM.recorder["frames"]:
                    writer.writerow([fr["ts_ms"], fr["bus"], fr["id"], fr["dlc"], fr["data"]])
                csv_bytes = buf.getvalue().encode("utf-8")
                self._send_bytes(
                    200,
                    "text/csv; charset=utf-8",
                    csv_bytes,
                    {"Content-Disposition": 'attachment; filename="can_sim_capture.csv"'},
                )
                return

            if path == "/api/can/telemetry":
                self._send_json(200, {**SIM.telemetry, "canTxAllowed": SIM.can_tx_allowed})
                return

            if path == "/api/can/tx-switch":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "canTxAllowed": SIM.can_tx_allowed,
                        "mode": "normal" if SIM.can_tx_allowed else "listen-only",
                        "quiesced": False,
                    },
                )
                return

            if path == "/torque_nag/status":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "nag_active": False,
                        "torque_nm": SIM.telemetry["torque_nm"],
                        "assist_ready": True,
                        "controlArmed": SIM.can_tx_allowed and SIM.telemetry["gear"] == "D",
                        "controlBlockReason": "armed" if (SIM.can_tx_allowed and SIM.telemetry["gear"] == "D") else ("tx_disabled_listen_only" if not SIM.can_tx_allowed else "not_in_drive"),
                        "periodicTxCount": 0,
                        "helperTxCount": 0,
                    },
                )
                return

            if path == "/management/status":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "revision": 1,
                        "locked": False,
                        "pending": False,
                        "reason": "none",
                        "state": "unlocked",
                        "apRunning": True,
                        "staOnline": True,
                        "otaBusy": False,
                        "canTxAllowed": SIM.can_tx_allowed,
                        "spiffsMounted": True,
                        "spiffsUsedBytes": 4096,
                        "spiffsTotalBytes": 4063232,
                        "fsdRecordTotal": 12,
                        "fsdRecordSubtotal": 3,
                    },
                )
                return

            if path == "/cloud/status":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "enabled": False,
                        "configured": False,
                        "conflict": False,
                        "state": "disabled",
                    },
                )
                return

            if path == "/cloud/config":
                self._send_json(200, {"ok": True, "endpoint": "", "hasToken": False, "autoSync": False})
                return

            if path == "/cloud/settings/conflict":
                self._send_json(200, {"ok": True, "conflict": False, "localRevision": 1, "cloudRevision": 1})
                return

            if path == "/device/identity":
                self._send_json(200, {"ok": True, "deviceId": "aabbccddeeff0011", "device_id": "aabbccddeeff0011"})
                return

            if path == "/driver_profiles":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "activeId": 1,
                        "drivers": [
                            {"id": 1, "name": "Default Driver", "seatSlot": 1, "active": True},
                            {"id": 2, "name": "Highway", "seatSlot": 2, "active": False},
                        ],
                        "profiles": SIM.driver_profiles,
                    },
                )
                return

            if path == "/gateway/status":
                self._send_json(200, {"active": SIM.configs["gateway"]["bridge_enabled"], "dropped": 0, "forwarded": 1204})
                return

            config_map = {
                "/api/vehicle-protocol/config": "vehicle_protocol",
                "/api/assist-mode/config": "assist_mode",
                "/api/v14-activation-mode/config": "v14_activation",
                "/fsd_activation/config": "fsd_activation",
                "/speed_target/config": "speed_target",
                "/rear_fog/config": "rear_fog",
                "/ap_features/config": "ap_features",
                "/ambient_config": "ambient",
                "/api/seat/scenes": "seat_scenes",
                "/api/voice/config": "voice",
                "/config/ble_obstacle": "ble_obstacle",
                "/config/uss_radar": "uss_radar",
                "/api/vin-broadcast": "vin_broadcast",
                "/gateway/config": "gateway",
                "/config": "general",
            }
            if path in config_map:
                self._send_json(200, SIM.configs[config_map[path]])
                return

            if path == "/api/can-experiment/status":
                self._send_json(200, SIM.can_experiment)
                return

            if path == "/api/can-experiment/presets":
                self._send_json(200, {"presets": SIM.can_experiment["presets"]})
                return

        self._send_json(404, {"error": "not_found", "path": path})

    def do_POST(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path
        body = self._read_json_body()

        with SIM.lock:
            SIM.request_count += 1

            if path == "/api/can/tx-switch":
                val = str(body.get("enabled", "1")).lower()
                SIM.can_tx_allowed = val in ("1", "true", "on")
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "canTxAllowed": SIM.can_tx_allowed,
                        "mode": "normal" if SIM.can_tx_allowed else "listen-only",
                        "quiesced": False,
                    },
                )
                return

            if path == "/sim/inject":
                if "gear" in body and body["gear"] in ("P", "R", "N", "D"):
                    SIM.telemetry["gear"] = body["gear"]
                    SIM.telemetry["ids"]["0x118"]["gear"] = body["gear"]
                    SIM.telemetry["ids"]["0x118"]["rx_count"] += 1
                if "ap_state" in body:
                    ap = int(body["ap_state"])
                    SIM.telemetry["ap_state"] = ap
                    SIM.telemetry["ids"]["0x399"]["ap_state"] = ap
                    SIM.telemetry["ids"]["0x399"]["rx_count"] += 1
                if "speed_kph" in body:
                    spd = float(body["speed_kph"])
                    SIM.telemetry["speed_kph"] = spd
                    SIM.telemetry["ids"]["0x31A"]["speed_kph"] = spd
                    SIM.telemetry["ids"]["0x31A"]["rx_count"] += 1
                if "wifi_connected" in body:
                    connected = bool(body["wifi_connected"])
                    SIM.wifi["connected"] = connected
                    SIM.wifi["connectionState"] = "online" if connected else "idle"
                if "frame" in body and isinstance(body["frame"], dict):
                    fr = body["frame"]
                    cid = str(fr.get("id", "0x3F5"))
                    data = str(fr.get("data", "0000000000000000"))
                    bus = int(fr.get("bus", 0))
                    SIM.recorder["frames"].append(
                        {"ts_ms": int((time.time() - SIM.start_time) * 1000), "bus": bus, "id": cid, "dlc": len(data) // 2, "data": data}
                    )
                    if cid in SIM.telemetry["ids"]:
                        SIM.telemetry["ids"][cid]["rx_count"] += 1
                self._send_json(200, {"ok": True, "telemetry": SIM.telemetry})
                return

            if path == "/reboot":
                SIM.start_time = time.time()
                self._send_json(200, {"ok": True, "message": "Simulated reboot complete"})
                return

            if path == "/onboarding/complete":
                SIM.onboarding_completed = True
                self._send_json(200, {"ok": True, "completed": True})
                return

            if path == "/factory-reset":
                SIM.factory_reset_count += 1
                SIM.pin_layout = "A"
                self._send_json(200, {"ok": True, "simulated": True, "count": SIM.factory_reset_count})
                return

            if path == "/ota/slot":
                slot = body.get("slot") or ("ota_1" if SIM.ota["active_slot"] == "ota_0" else "ota_0")
                SIM.ota["active_slot"] = slot
                SIM.ota["next_slot"] = "ota_0" if slot == "ota_1" else "ota_1"
                self._send_json(200, {"ok": True, "active_slot": SIM.ota["active_slot"]})
                return

            if path in ("/ota/start", "/ota/upload"):
                SIM.ota["state"] = "simulated_complete"
                SIM.ota["progress"] = 100
                self._send_json(200, {"ok": True, "state": SIM.ota["state"], "progress": 100})
                return

            if path == "/ota/cancel":
                SIM.ota["state"] = "idle"
                SIM.ota["progress"] = 0
                self._send_json(200, {"ok": True, "state": "idle"})
                return

            if path == "/ota/online/check":
                SIM.ota["online_status"] = "up_to_date"
                self._send_json(200, {"ok": True, "latest": SIM.ota["online_latest"], "status": "up_to_date"})
                return

            if path == "/ota/online/madrid":
                SIM.ota["madrid_enabled"] = bool(body.get("enabled", not SIM.ota["madrid_enabled"]))
                self._send_json(200, {"ok": True, "madrid_enabled": SIM.ota["madrid_enabled"]})
                return

            if path == "/ota/online/install":
                self._send_json(200, {"ok": True, "status": "simulated_up_to_date"})
                return

            if path == "/wifi/scan":
                SIM.wifi["scanState"] = "done"
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "networks": SIM.wifi["networks"],
                    },
                )
                return

            if path == "/wifi/connect":
                ssid = body.get("ssid", "SimHomeWiFi")
                SIM.wifi["connectedSsid"] = ssid
                SIM.wifi["savedSsid"] = ssid
                SIM.wifi["connected"] = True
                SIM.wifi["connectionState"] = "online"
                SIM.wifi["configurationState"] = "stored"
                SIM.wifi["connectAttempts"] += 1
                self._send_json(200, {"ok": True, "wifi": SIM.wifi})
                return

            if path == "/wifi/disconnect":
                SIM.wifi["connected"] = False
                SIM.wifi["connectedSsid"] = ""
                SIM.wifi["connectionState"] = "idle"
                SIM.wifi["disconnectEvents"] += 1
                self._send_json(200, {"ok": True, "wifi": SIM.wifi})
                return

            if path == "/wifi/forget":
                SIM.wifi["connected"] = False
                SIM.wifi["connectedSsid"] = ""
                SIM.wifi["savedSsid"] = ""
                SIM.wifi["connectionState"] = "idle"
                SIM.wifi["configurationState"] = "empty"
                self._send_json(200, {"ok": True, "wifi": SIM.wifi})
                return

            if path == "/wifi/ap-config":
                if "ssid" in body:
                    SIM.wifi["apSsid"] = body["ssid"]
                if "enabled" in body:
                    SIM.wifi["apRunning"] = bool(body["enabled"])
                self._send_json(200, {"ok": True, "wifi": SIM.wifi})
                return

            if path == "/wifi/ap-auto-off":
                if "enabled" in body:
                    SIM.wifi["apAutoOffEnabled"] = bool(body["enabled"])
                self._send_json(200, {"ok": True, "apAutoOffEnabled": SIM.wifi["apAutoOffEnabled"]})
                return

            if path == "/can_pin_layout":
                layout = str(body.get("layout", "A")).upper()
                if layout not in PIN_LAYOUTS:
                    self._send_json(400, {"ok": False, "error": "invalid_layout"})
                    return
                SIM.pin_layout = layout
                self._send_json(200, {"ok": True, "active": layout, "layout": PIN_LAYOUTS[layout]})
                return

            if path == "/rec_start":
                SIM.recorder["recording"] = True
                self._send_json(200, {"ok": True, "recording": True})
                return

            if path == "/rec_stop":
                SIM.recorder["recording"] = False
                self._send_json(200, {"ok": True, "recording": False})
                return

            if path == "/rec_clear":
                SIM.recorder["frames"].clear()
                self._send_json(200, {"ok": True, "frames": 0})
                return

            if path == "/fsd_auto_start/master":
                SIM.configs["fsd_activation"]["auto_start"] = bool(body.get("enabled", True))
                self._send_json(200, {"ok": True, "config": SIM.configs["fsd_activation"]})
                return

            if path == "/rear_fog/runtime":
                SIM.configs["rear_fog"]["runtime_on"] = bool(body.get("on", not SIM.configs["rear_fog"]["runtime_on"]))
                SIM.telemetry["rear_fog"] = SIM.configs["rear_fog"]["runtime_on"]
                self._send_json(200, {"ok": True, "runtime_on": SIM.configs["rear_fog"]["runtime_on"]})
                return

            if path == "/seat_action":
                self._send_json(200, {"ok": True, "action": body.get("action", "noop"), "simulated": True})
                return

            if path == "/cloud/test":
                self._send_json(503, {"ok": False, "error": "cloud_unconfigured"})
                return

            if path == "/fsd_records/subtotal/reset":
                self._send_json(200, {"ok": True, "subtotalReset": True, "spiffsPersisted": True, "subtotal": 0})
                return

            if path == "/api/auth/settings":
                en = str(body.get("enabled", "0")).lower() in ("1", "true", "on")
                self._send_json(200, {"ok": True, "enabled": en, "persistence": "stored"})
                return

            post_config_map = {
                "/api/vehicle-protocol/config": "vehicle_protocol",
                "/api/assist-mode/config": "assist_mode",
                "/api/v14-activation-mode/config": "v14_activation",
                "/fsd_activation/config": "fsd_activation",
                "/speed_target/save": "speed_target",
                "/rear_fog/config": "rear_fog",
                "/ap_features/save": "ap_features",
                "/ambient_config": "ambient",
                "/api/seat/scenes": "seat_scenes",
                "/api/voice/config": "voice",
                "/config/ble_obstacle": "ble_obstacle",
                "/config/uss_radar": "uss_radar",
                "/api/vin-broadcast": "vin_broadcast",
                "/gateway/config": "gateway",
                "/save": "general",
            }
            if path in post_config_map:
                key = post_config_map[path]
                SIM.configs[key].update(body)
                self._send_json(200, {"ok": True, "config": SIM.configs[key]})
                return

            if path == "/api/can-experiment/presets":
                preset_id = body.get("id") or f"preset_{len(SIM.can_experiment['presets']) + 1}"
                preset = {**body, "id": preset_id}
                SIM.can_experiment["presets"].append(preset)
                self._send_json(200, {"ok": True, "preset": preset})
                return

            if path == "/api/can-experiment/listen":
                SIM.can_experiment["listening"] = True
                self._send_json(200, {"ok": True, "listening": True})
                return

            if path == "/api/can-experiment/listen/stop":
                SIM.can_experiment["listening"] = False
                self._send_json(200, {"ok": True, "listening": False})
                return

            if path == "/api/can-experiment/source/confirm":
                SIM.can_experiment["source_confirmed"] = True
                self._send_json(200, {"ok": True, "source_confirmed": True})
                return

            if path == "/api/can-experiment/validate":
                SIM.can_experiment["validated"] = True
                self._send_json(200, {"ok": True, "validated": True})
                return

            if path == "/api/can-experiment/start":
                SIM.can_experiment["running"] = True
                self._send_json(200, {"ok": True, "running": True})
                return

            if path == "/api/can-experiment/stop":
                SIM.can_experiment["running"] = False
                self._send_json(200, {"ok": True, "running": False})
                return

        self._send_json(404, {"error": "not_found", "path": path})

    def do_DELETE(self) -> None:
        parsed = urlparse(self.path)
        if parsed.path == "/api/can-experiment/presets":
            qs = parse_qs(parsed.query)
            pid = (qs.get("id") or [""])[0]
            with SIM.lock:
                SIM.can_experiment["presets"] = [p for p in SIM.can_experiment["presets"] if p.get("id") != pid]
                self._send_json(200, {"ok": True, "presets": SIM.can_experiment["presets"]})
            return
        self._send_json(404, {"error": "not_found", "path": parsed.path})


def main() -> None:
    parser = argparse.ArgumentParser(description="ESP32-P4 Firmware Rebuild PC Simulator")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    args = parser.parse_args()

    server = ThreadingHTTPServer((args.host, args.port), SimulatorHandler)
    print(f"ESP32-P4 PC Simulator listening on http://{args.host}:{args.port}/ (console: /sim)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
