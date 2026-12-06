# ESP32-P4 / ESP32-C5 固件逆向分析与重建工程

> [!CAUTION]
> **高风险安全警告 — 严禁直接刷车 / 上车测试！**
> 1. 当前重建固件（`v0.47.1`）**与原厂参考固件 `P2.3.0.3` 并不功能等价，也不具备同等行车安全保护**，且尚未在真实 ESP32-P4 + ESP32-C5 硬件上完成端到端联调。
> 2. 车控相关模块（协议、FSD/AP 辅助功能、座舱、雷达与语音等）目前仅为 **HTTP API 与 NVS 配置骨架**，尚未对接原版闭环控制逻辑、CAN 校验码（CRC / Rolling Counter）及档位安全互锁。
> 3. **已知高风险传输链路**：`can_bus.c` 在使用引脚布局 0/1 或自动探测成功时会以 `TWAI normal` 模式启动总线；`can_experiment.c` 通过 HTTP 暴露了可触发 `can_bus_transmit()` 的实验发帧入口，而当前工程**尚未实现 `/auth/login` 登录鉴权**，也缺乏完整的实车状态互锁。在完成严格逆向核对与台架验证前，**切勿将重建固件接入车辆 CAN 总线**。

---

## 1. 项目整体结构

本仓库已统一为全 ASCII 路径，可在 Windows / Linux / macOS 跨机拉取继续研究与编译：

```text
esp32/
├── README.md                                 # 根目录总览、项目结构与安全审计报告（本文件）
├── reference-firmware/                       # 原始参考固件样本（禁止修改原件）
│   ├── P4-P2.3.0.3-V3.2-C5-f59717fb-EXPERIMENTAL-16MiB-LineFlash.bin  # 16 MiB 整片镜像
│   └── P4-P2.3.0.3-V3.2-C5-f59717fb-EXPERIMENTAL-OTA.bin              # 3,037,328 字节 OTA 镜像
├── analysis-P2.3.0.3/                        # Ghidra 逆向工程与静态分析导出物
│   ├── P4-Firmware.gpr / .rep/               # Ghidra 分析工程（主项目）
│   ├── P4-Firmware-RV32.gpr / .rep/          # Ghidra RISC-V 工程
│   ├── p4-import.elf                         # 重组 ELF（用于符号与段映射）
│   ├── image-map.json                        # 原版 OTA 7 个内存段映射
│   ├── segment-0..6-*.bin                    # 从原版 OTA 切出的 Flash/IRAM/DRAM 段
│   ├── route-inventory.tsv                   # 从原固件注册点提取的 64 条路由清单
│   ├── embedded-web.html.txt                 # 从原固件提取的 1,045,183 字节内嵌网页
│   ├── TraceDashboardVersion.java            # Ghidra 版本追踪脚本
│   ├── version-decompile.txt / -rv32.txt     # 版本与部分接口反编译文本
│   ├── wifi-status-decompile.txt             # /wifi/status 反编译文本
│   ├── hosted-config-decompile.txt / callers # ESP-Hosted SDIO 配置反编译与调用链
│   ├── management-status-decompile.txt       # 管理状态接口反编译文本
│   └── entry-rv32.asm / version-trace.asm    # 入口与关键汇编追踪片段
└── firmware-rebuild/                         # 基于 ESP-IDF 6.1.1 重建的 C 工程（当前基线 0.47.1）
    ├── README.md                             # 重建工程模块说明与 0.1.0–0.47.1 演进记录
    ├── HANDOFF.md                            # 开发交接文档与构建缓存说明
    ├── CMakeLists.txt / sdkconfig* / partitions.csv
    ├── main/                                 # 31 个 C 源文件及对应头文件 + 内嵌网页
    │   ├── main.c                            # HTTP 服务与 72 个 URI 注册入口
    │   ├── dashboard.c / dashboard.html      # 56,370 字节离线管理页
    │   ├── board_* / system_status.* / hosted_diagnostics.* / web_diagnostics.*
    │   ├── management_* / station_uplink.* / wifi_* / firmware_*
    │   ├── can_bus.* / can_recorder.* / tesla_can.* / can_experiment.*
    │   └── vehicle_protocol.* / vehicle_features.* / vehicle_cabin.*
    ├── tools/
    │   ├── build-p4.ps1                      # ESP-IDF 6.1.1 构建与分区/镜像校验脚本
    │   ├── pc_simulator.py                   # PC 无硬件 HTTP + CAN 调试模拟器（/ 与 /sim）
    │   └── verify_ota_manifest.py            # OTA 清单离线核对工具
    └── artifacts/                            # 0.1.0 ~ 0.47.1 已校验归档构建产物
```

---

## 2. 另一台电脑拉取、编译与调试

### 2.1 拉取仓库
```powershell
git clone https://github.com/Ronnie2026/esp32-c5-fsd.git
cd esp32-c5-fsd
```

### 2.2 PC 无硬件调试模拟器（推荐先调试 UI 与接口）
```powershell
cd firmware-rebuild
python .\tools\pc_simulator.py --port 8080
```
- 管理主界面：`http://127.0.0.1:8080/`（直接加载 `main/dashboard.html`）
- 模拟器与 CAN 帧注入控制台：`http://127.0.0.1:8080/sim`

### 2.3 ESP-IDF 6.1.1 编译（目标：ESP32-P4 rev 3.1 / 16 MiB Flash）
在已配置 **ESP-IDF 6.1.1** 的环境中：
```powershell
cd firmware-rebuild
.\tools\build-p4.ps1 -OutputDirectory .\artifacts\new-build
```
或标准 ESP-IDF 命令：
```powershell
idf.py set-target esp32p4
idf.py build
```

---

## 3. 原版 BIN (`P2.3.0.3`) 与重建版 (`0.47.1`) 对比与反编译缺漏审计

### 3.1 基础镜像与分区结构对比
| 对比维度 | 原版 `P2.3.0.3` 样本 | 重建版 `0.47.1` | 核对结论 |
| :--- | :--- | :--- | :--- |
| 分区表（`0x8000`） | `nvs` / `otadata` / `app0`(6 MiB) / `app1`(6 MiB) / `spiffs`(3968 KiB) / `coredump`(64 KiB) | `partitions.csv` 与原版 `0x8000` 逐字节一致 | **100% 一致** |
| SDK 与工具链 | ESP-IDF `v5.5.5`（2026-11-27 编译） | ESP-IDF `6.1.1` | 跨大版本重建，驱动 API 有差异 |
| 应用 OTA 体积 | `3,037,328` 字节（`.text` `2,129,760` B，`.rodata` `660,692` B） | `1,158,912` 字节 | **尚差约 `1.88 MB` 代码与资产未复原** |
| 内嵌网页大小 | `1,045,183` 字节（`embedded-web.html.txt`） | `56,370` 字节（`main/dashboard.html`） | 当前仅覆盖基础管理与诊断界面，车控/云端/自动泊车等 UI 尚未合入 |
| C5 协处理器镜像 | LineFlash 中未扫描到独立 ESP32-C5 标准镜像 | 未包含 C5 固件 | 依赖板卡预置兼容 ESP-Hosted 协处理器固件 |

### 3.2 HTTP 路由覆盖对比
1. **`route-inventory.tsv` 对照**：原清单 64 条路由中，`main.c` 已注册 **63 条**（`route-inventory.tsv` 中缺失 **`/coredump.bin`** 下载接口），另外新增了 9 条 `/api/can-experiment/*` 与 `/api/can/telemetry` 调试接口。
2. **直接从原版 `.rodata` 提取到的 65 个路由字符串对比**：除 `/coredump.bin` 外，发现 **21 个未在 `main.c` 注册的原版路由**：
   - **认证与升级授权（安全关键）**：`/auth/login`、`/auth/status`、`/api/auth/settings`、`/ota/authorize`、`/ota/authorize/status`
   - **自动泊车与 FSD 记录**：`/autopark/control`、`/autopark/status`、`/fsd_records/clear`、`/fsd_records/subtotal/reset`
   - **云同步与开发者接口**：`/cloud/developer`、`/cloud/enabled`、`/cloud/settings/restore`、`/cloud/status`、`/cloud/test`、`/cloud/upload`
   - **Captive Portal / 状态 / 座椅提醒**：`/gen_204`、`/generate_204`、`/hotspot-detect.html`、`/management/status`、`/reboot/status`、`/api/dnd/seat-alert`

### 3.3 车控 / CAN / 硬件模块实装程度审计
| 模块文件 | 当前实际状态 | 安全与功能缺口 |
| :--- | :--- | :--- |
| `management_*`, `wifi_*`, `board_*`, `system_status.c`, `firmware_*` | 已按反编译结果重写 C 逻辑 | **尚未在真实 P4+C5 板卡联调验证**（如 SDIO 链路、OTA 回退、RTC 故障留存、C5/Madrid 联调） |
| `can_bus.c` (751 行) | 3 路 TWAI 驱动 + 3 套 `.rodata` 引脚表 + Listen-Only 自动探测 | 布局 0/1 或探测后可进入 **`TWAI normal` 模式**，允许发送报文；总线掉线/Bus-Off 长期恢复未实车验证 |
| `can_recorder.c` (255 行) | PSRAM CAN 帧缓冲与 CSV 导出 | 依赖实车/模拟器输入验证 |
| `tesla_can.c` (123 行) | 8 个 ID 被动解码（`0x118/0x31A/0x399/0x3F5/0x3FD/0x273/0x3C2/0x286`） | **字段位域尚未与 Ghidra 原版 CAN 解析函数逐字节反编译对齐**，存在误判车速/档位/AP 状态风险 |
| `can_experiment.c` (345 行) | 预设管理 + 监听/验证 + 调用 `can_bus_transmit()` 发送帧 | **高风险**：无登录鉴权、未验证原版发送频率限制与车辆状态安全互锁 |
| `vehicle_protocol.c` / `vehicle_features.c` / `vehicle_cabin.c` | **仅 NVS 配置读写 + HTTP JSON 接口桩** | **无任何 CAN TX/RX 控制闭环**；原版提及的 **BLE 避障**、**音频/TTS 语音播报**、**FSD/AP/扭矩消除/后雾灯/座椅/氛围灯/USS 雷达** 底层驱动与控制状态机均未实装 |

### 3.4 反编译工作覆盖缺口（`analysis-P2.3.0.3/`）
目前仓库中留存的文本反编译记录主要集中于 **管理框架层**：
- 已反编译留档：版本接口、`/wifi/status`、ESP-Hosted SDIO GPIO 配置、`/management/status`、64 条路由清单元数据。
- **尚未系统反编译（当前最大的盲区）**：
  1. 原版 CAN 接收解析、网关白名单过滤、TX 报文编码、CRC8/Checksum 与 Rolling Counter 算法；
  2. FSD 自动激活、Autopilot、扭矩提示（`torque_nag`）、Autopark、后雾灯、限速偏移等全部安全敏感控制状态机；
  3. 蓝牙（NimBLE/BLE）、语音提示（WAV/PCM/TTS）、SPIFFS 文件读写、`B40NET/recordV1` 存储格式；
  4. `/auth/login` 会话认证机制、`/ota/authorize` 与清单验签、Madrid（ESP32-C5）在线协同升级协议及云同步 `/cloud/*`。
