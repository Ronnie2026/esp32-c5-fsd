# ESP32-P4 / ESP32-C5 固件逆向分析与重建工程

> [!CAUTION]
> **高风险安全警告 — 未完成台架与实车 4 阶段验证前严禁直接控车！**
> 1. 当前重建固件（`v0.56.0`）**已完成 CAN 核心功能全部模块（网关跨总线主动转发、`0x273` 三路子状态机与周期调度、`0x3EE`/`0x255`/`0x346` 辅助处理器、TX 重编码与安全预检）的静态反编译、C 语言重构与 115 项离线仿真测试**，但刻意裁减了 BLE/TTS/云端/完整原版前端等外围模块（应用体积约 `1.19 MB` vs 原版 `3.04 MB`），且尚未在真实 ESP32-P4 + ESP32-C5 硬件与台架 USB-CAN 环境下实机联调。
> 2. **运行时 CAN 发送开关（`v0.52.1` 起默认关闭，可在线一键开启）**：[Kconfig.projbuild](firmware-rebuild/main/Kconfig.projbuild) 与 [sdkconfig.defaults](firmware-rebuild/sdkconfig.defaults) 默认设置 `CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX` 为**关闭（`n` / `listen-only`）**，首次上电默认纯只读监听、物理层不发任何报文以保证最大安全；可在管理页「CAN 发送开关」或 `GET/POST /api/can/tx-switch`（持久化至 NVS `p4_can/tx_enabled`）随时一键开启/关闭。
> 3. **CAN 核心拼图已闭合（`v0.56.0`）**：已按照 Ghidra `can-tx-core-decompile.txt` 完成 **`can_gateway.c`（24 槽过滤 + 跨总线主动转发）、`can_helpers.c`（`0x3EE`/`0x3E8`/`0x257`/`0x255`/`0x12B`/`0x346`）、`can_control_loop.c`（安全预检 + `0x273` 三路子状态机 + `100ms` 周期调度）与 `can_tx_encoder.c`（7 路核心 TX ID 重编码 + Rolling Counter）**，并通过 115 项离线仿真校验（`test_can_parity.py` + `test_can_control_loop.py` + `test_can_helpers_and_gw.py`）；外围 BLE 与语音/TTS 驱动按聚焦策略暂不合入。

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
│   ├── DecompileCanAndAuth.java              # Ghidra CAN 引擎与鉴权/控制路由批量反编译脚本
│   ├── can-and-auth-decompile.txt            # FUN_ram_4815910c 等 30 个函数反编译导出（8,529 行）
│   ├── DecompileHandlersBatch2.java          # Ghidra 第 2 批关键业务路由回调反编译脚本
│   ├── handlers-batch2-decompile.txt         # /auth/login、/ota/authorize、/autopark/* 等 10 个核心回调（2,787 行）
│   ├── DecompileCanTxCore.java               # Ghidra CAN TX 调度、重编码器、网关白名单与控制动作导出脚本
│   ├── can-tx-core-decompile.txt             # can_tx_rewriter/scheduler/gateway_filter 等 10 个核心函数（2,240 行）
│   ├── version-decompile.txt / -rv32.txt     # 版本与部分接口反编译文本
│   ├── wifi-status-decompile.txt             # /wifi/status 反编译文本
│   ├── hosted-config-decompile.txt / callers # ESP-Hosted SDIO 配置反编译与调用链
│   ├── management-status-decompile.txt       # 管理状态接口反编译文本
│   └── entry-rv32.asm / version-trace.asm    # 入口与关键汇编追踪片段
└── firmware-rebuild/                         # 基于 ESP-IDF 6.1.1 重建的 C 工程（当前基线 0.53.0）
    ├── README.md                             # 重建工程模块说明与 0.1.0–0.53.0 演进记录
    ├── HANDOFF.md                            # 开发交接文档与构建缓存说明
    ├── CMakeLists.txt / sdkconfig* / partitions.csv
    ├── main/                                 # 34 个 C 源文件及对应头文件 + 内嵌网页
    │   ├── main.c                            # HTTP 服务与 114 个方法+URI 句柄（95 条独立路径）注册入口
    │   ├── dashboard.c / dashboard.html      # 57,800+ 字节离线管理页
    │   ├── board_* / system_status.* / hosted_diagnostics.* / web_diagnostics.*
    │   ├── management_* / station_uplink.* / wifi_* / firmware_*  # 含 management_auth.* 与 management_cloud.*
    │   ├── can_bus.* / can_recorder.* / tesla_can.* / can_gateway.* / can_experiment.*
    │   └── vehicle_protocol.* / vehicle_features.* / vehicle_cabin.*
    ├── tools/
    │   ├── build-p4.ps1                      # ESP-IDF 6.1.1 构建与分区/镜像校验脚本
    │   ├── pc_simulator.py                   # PC 无硬件 HTTP + CAN 调试模拟器（/ 与 /sim）
    │   └── verify_ota_manifest.py            # OTA 清单离线核对工具
    └── artifacts/                            # 0.1.0 ~ 0.53.0 已校验归档构建产物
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

## 3. 原版 BIN (`P2.3.0.3`) 与重建版 (`0.56.0`) 对比与反编译缺漏审计

### 3.1 基础镜像与分区结构对比
| 对比维度 | 原版 `P2.3.0.3` 样本 | 重建版 `0.56.0` | 核对结论 |
| :--- | :--- | :--- | :--- |
| 分区表（`0x8000`） | `nvs` / `otadata` / `app0`(6 MiB) / `app1`(6 MiB) / `spiffs`(3968 KiB) / `coredump`(64 KiB) | `partitions.csv` 与原版 `0x8000` 逐字节一致 | **100% 一致** |
| SDK 与工具链 | ESP-IDF `v5.5.5`（2026-11-27 编译） | ESP-IDF `6.1.1` | 跨大版本重建，驱动 API 有差异 |
| 应用 OTA 体积 | `3,037,328` 字节（`.text` `2,129,760` B，`.rodata` `660,692` B） | `1,186,688` 字节（`0x121b80`） | **CAN 核心已闭合；外围 BLE/音频/云端 UI 等约 `1.85 MB` 未含** |
| 内嵌网页大小 | `1,045,183` 字节（`embedded-web.html.txt`） | `57,800+` 字节（`main/dashboard.html`，含 CAN 发送开关） | 当前仅覆盖基础管理、诊断与 CAN 开关界面，车控/云端/自动泊车 UI 尚未合入 |
| C5 协处理器镜像 | LineFlash 中未扫描到独立 ESP32-C5 标准镜像 | 未包含 C5 固件 | 依赖板卡预置兼容 ESP-Hosted 协处理器固件 |

### 3.2 HTTP 路由覆盖对比
1. **`route-inventory.tsv` 与 `.rodata` 全量路由对照**：`route-inventory.tsv` **`64/64`（100%）** 且原版 `.rodata` 提取的 **`65/65`（100%）** 路由已全量注册；`v0.52.0` 新增 `GET/POST /api/can/tx-switch`（累计 `114` 个方法+URI 句柄 / `95` 条独立路径）。
2. **注意“路由注册 100%”不等于“后端业务 100% 复原”**：其中 `/cloud/*` 与 `/autopark/control` 等仍为状态/安全桩，尚未连接远端云服务与实车自动泊车闭环。

### 3.3 车控 / CAN / 硬件模块实装程度审计
| 模块文件 | 当前实际状态 | 安全与功能缺口 |
| :--- | :--- | :--- |
| `management_*`, `wifi_*`, `board_*`, `system_status.c`, `firmware_*` | 已按反编译结果重写 C 逻辑 | **尚未在真实 P4+C5 板卡联调验证**（如 SDIO 链路、OTA 回退、RTC 故障留存、C5/Madrid 联调） |
| `can_bus.c` | 3 路 TWAI + 3 套引脚表 + 自动探测 + 代际计数 + **运行时 NVS 持久化发帧开关 `GET/POST /api/can/tx-switch`** | 默认关闭（`listen-only` 只读，可随时一键开启 `normal`）；总线故障恢复与实车长时间压力尚待实机验证 |
| `can_recorder.c` | PSRAM CAN 帧缓冲与 CSV 导出 | 依赖实车/模拟器输入验证 |
| `tesla_can.c` / `can_tx_encoder.c` / `can_helpers.c` / `can_control_loop.c` | `v0.51.0`–`v0.56.0` 已按 Ghidra 1:1 对齐 RX 解码（`0x118`/`0x31A`/`0x273`/`0x3F5`/`0x399`/`0x3A1`/`0x389`/`0x2BA`/`0x293`/`0x286`）、**`FUN_ram_48074f78` TX 重写器**、**`0x3EE`/`0x3E8`/`0x257`/`0x255`/`0x12B`/`0x346` 辅助器**、**`FUN_ram_4811d176` 安全预检**、**`0x273` 三路子状态机**与 **`100ms` 周期调度**（115 项离线仿真全过） | CAN 核心软件模块与离线测试已全部闭合；待真机/台架实测 CAN 时序与实车录包 |
| `can_gateway.c` | `v0.53.0`–`v0.56.0`：对照 `FUN_ram_4807c66a` 实现 24 槽去重保鲜过滤与 **跨总线主动镜像转发队列**（受 `gateway_enabled && can_bus_tx_allowed() && !quiesced` 门控），`/gateway/status` 暴露 `forwardedTx` / `forwardBlocked` / `staleDropped` / `dupDropped` | 实机三路总线硬件透传延迟待实测 |
| `can_experiment.c` | 预设管理 + 监听/验证 + **`confirmedGeneration` 代际强校验** + 随 `/api/can/tx-switch` 运行时切换放行/禁止 + **`v0.54.0` 全写接口 `401` 鉴权拦截** | 主动发帧周期循环调优仍待实机/实车联调 |
| `management_auth.c` / `management_cloud.c` | `v0.50.0`–`v0.54.0` 实现 `/auth/*`、`/ota/authorize*`、`/management/status`、`/fsd_records/*`、`/cloud/*`，并将 `management_auth_is_authenticated` 接入 **`can_bus` / `can_experiment` / `vehicle_features` / `vehicle_cabin` / `vehicle_protocol`** 全部写接口 | `/cloud/*` 远端上行协议仍待进一步反编译联调 |
| `vehicle_protocol.c` / `vehicle_features.c` / `vehicle_cabin.c` | 配置持久化 + 全写接口 `401` 鉴权拦截 + `vehicle_features_get_flags()` 对接车控闭环 + `/torque_nag/status` 实时暴露 `controlArmed` / `sessionEpoch` / `lastTxSeq` / `controlBlockReason` + `/autopark/*` 状态 + `/gateway/status` 实时统计 | **核心车控 CAN 闭环已接入 `can_control_loop.c`**；外围 **BLE 避障**、**音频/TTS** 与原厂大网页 UI 按聚焦策略暂缓恢复 |

### 3.4 反编译工作覆盖进度与缺口（`analysis-P2.3.0.3/`）
目前仓库已留存的反编译记录：
- 已反编译留档：版本接口、`/wifi/status`、ESP-Hosted SDIO GPIO 配置、`/management/status`、64 条路由清单元数据、**`can-and-auth-decompile.txt`**（CAN 主引擎 `FUN_ram_4815910c` 等 30 个函数）、第 2 批 **`handlers-batch2-decompile.txt`**（`/auth/*`、`/ota/authorize`、`/coredump.bin`、`/autopark/*`、`/torque_nag/status` 等 10 个核心业务回调，2,787 行），以及第 3 批 **`can-tx-core-decompile.txt`**（`can_tx_rewriter` `0x48074f78`、`can_tx_scheduler` `0x4807d7d4`、`can_gateway_filter` `0x4807c66a`、`0x273` 控制动作与 TX 前置校验等 10 个核心函数，2,240 行）。
- **尚未合入与待上板验证清单（聚焦核心车控后）**：
  1. **板卡与台架四步验证（核心车控已具备源码，待硬件到手实施）**：上电串口确认 P4↔C5 SDIO、`listen-only` 实车录包回放校验、桌面 USB-CAN 台架对比原版发出帧；
  2. 原版车控核心函数（`FUN_ram_48074f78`、`FUN_ram_4807c66a`、`FUN_ram_4811d176`、`FUN_ram_4807d7d4`、`FUN_ram_480c7882`/`48107100`/`4811667c` 核心预检）已全部完成静态分析转译并接入核心闭环；
  3. 蓝牙（NimBLE/BLE）、语音提示（WAV/PCM/TTS）、SPIFFS 文件读写、`B40NET/recordV1` 存储格式（非核心外围，暂缓）；
  4. OTA 清单独立验签格式、Madrid（ESP32-C5）在线协同升级协议及云端上行 `/cloud/*`（非核心外围，暂缓）。
