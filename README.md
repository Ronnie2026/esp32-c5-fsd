# ESP32-P4 / ESP32-C5 固件逆向分析与重建工程

> [!CAUTION]
> **高风险安全警告 — 未完成台架与实车 4 阶段验证前严禁直接控车！**
> 1. 当前重建固件（`v0.58.1`）**已嵌入原版「T-2CAN FSD 设置」主界面（含顶部 CAN 安全发送开关条、开发者模式免密进入、安全声明「记住我」持久化），并完成 CAN 核心全量闭环与外围扩展模块重构（144 项离线测试全过 + 浏览器 0 报错验证）**，尚未在真实 ESP32-P4 + ESP32-C5 硬件与台架 USB-CAN 环境下实机联调。
> 2. **运行时 CAN 发送开关（`v0.52.1` 起默认关闭，可在线一键开启）**：[Kconfig.projbuild](firmware-rebuild/main/Kconfig.projbuild) 与 [sdkconfig.defaults](firmware-rebuild/sdkconfig.defaults) 默认设置 `CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX` 为**关闭（`n` / `listen-only`）**，首次上电默认纯只读监听、物理层不发任何报文以保证最大安全；可在管理页「CAN 发送开关」或 `GET/POST /api/can/tx-switch`（持久化至 NVS `p4_can/tx_enabled`）随时一键开启/关闭。
> 3. **CAN 核心拼图已闭合（`v0.56.0`）**：已按照 Ghidra `can-tx-core-decompile.txt` 完成 **`can_gateway.c`（24 槽过滤 + 跨总线主动转发）、`can_helpers.c`（`0x3EE`/`0x3E8`/`0x257`/`0x255`/`0x12B`/`0x346`）、`can_control_loop.c`（安全预检 + `0x273` 三路子状态机 + `100ms` 周期调度）与 `can_tx_encoder.c`（7 路核心 TX ID 重编码 + Rolling Counter）**，并通过 115 项离线仿真校验（`test_can_parity.py` + `test_can_control_loop.py` + `test_can_helpers_and_gw.py`）；外围 BLE 与语音/TTS 驱动按聚焦策略暂不合入。

---

## 1. 项目整体结构

本仓库已统一为全 ASCII 路径，可在 Windows / Linux / macOS 跨机拉取继续研究与编译：

### 目录角色速查（源码 vs 分析资料 vs 可烧录 `.bin`）

| 目录 | 定位与用途 | 是否为源码 | 是否有可烧录 `.bin` |
| :--- | :--- | :--- | :--- |
| **`firmware-rebuild/`** | **真正的 C 语言重构源代码工程**（ESP-IDF 6.1.x），包含 `main/` 核心源码、`tools/` 测试与模拟器脚本，以及架构文档 [ARCHITECTURE.md](firmware-rebuild/ARCHITECTURE.md)。 | **是（主源码）** | 本地执行 `idf.py build` 后生成于 `firmware-rebuild/build/`（该目录被 `.gitignore` 忽略，不进 Git） |
| **`releases/`**（如 `releases/v0.58.1/`） | **重构版发布产物归档**：存放已打包好的可直接烧录固件（`firmware.bin`、`firmware.factory.bin`、`partitions.bin`、`SHA256SUMS.txt`）。注意查看版本号目录，最新本地改动需在 `firmware-rebuild/` 重新编译。 | 否 | **是（重构版可烧录 `.bin`）** |
| **`analysis-P2.3.0.3/`** | **逆向分析与 Ghidra 反编译归档**：存放 `.java` 导出脚本、伪代码 `.txt` 与差异审计报告 [rv32-parity-audit.md](analysis-P2.3.0.3/rv32-parity-audit.md)。 | 否（分析参考） | 否 |
| **`reference-firmware/`** | **原厂参考二进制固件样本**（只读基准，严禁修改）：包含 16 MiB 线刷包与 OTA 包。 | 否 | **是（原版闭源 `.bin`，仅作逆向/对比基准）** |

> [!TIP]
> **当前最新本地编译产物位置（`v0.59.0`）**：在 `firmware-rebuild/` 下编译完成后，可直接烧录的镜像位于 `firmware-rebuild/build/`：
> - `build/bootloader/bootloader.bin`（偏移 `0x2000`）
> - `build/partition_table/partition-table.bin`（偏移 `0x8000`）
> - `build/p4_status_rebuild.bin`（主应用镜像，偏移 `0x10000`）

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

### 2.4 刷机与网页 OTA 升级指南（`firmware.factory.bin` vs `firmware.bin`）

在 `releases/<版本>/`（如 `releases/v0.59.0/`）下提供两个常用镜像，用途与烧录地址完全不同：

| 对比项 | `firmware.factory.bin`（串口线刷） | `firmware.bin`（网页 OTA / 单独刷 App） |
| :--- | :--- | :--- |
| **包含内容** | **全家桶合并包**：`0x2000` Bootloader + `0x8000` 分区表 + `0xe000` OTA 启动标志 + `0x10000` 主程序 | **纯主程序（App）本身** |
| **烧录起始地址** | **`0x0`**（从芯片 Flash 最开头覆盖） | **`0x10000`**（或由网页 OTA 自动写入空闲的 `ota_0`/`ota_1` 分区） |
| **适用场景** | 首次烧录、救砖、更换分区表、从原厂固件切换 | 已有固件后的日常升级、网页 OTA 上传 |

> [!IMPORTANT]
> **不能混用**：网页 OTA 只能上传 **`firmware.bin`**（其开头是 ESP32-P4 镜像头 `0xE9`）；如果误传 `firmware.factory.bin`，因其开头为 `0xFF` 填充与 Bootloader，OTA 校验会直接拒绝。

- **串口整片线刷命令**（将 `PORT` 替换为实际串口，如 `/dev/cu.usbmodem...` 或 `COMx`）：
  ```bash
  python -m esptool --chip esp32p4 -p PORT -b 460800 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 releases/v0.59.0/firmware.factory.bin
  ```
- **网页 OTA 升级**：在设备管理页的固件升级入口直接选择并上传 **`releases/v0.59.0/firmware.bin`**。
- **`partitions.bin`**：仅在单独刷写分区表（`0x8000`）时使用；烧录 `firmware.factory.bin` 时已包含在内，无需重复烧录。

---

## 3. 原版 BIN (`P2.3.0.3`) 与重建版 (`0.58.1`) 对比与反编译缺漏审计

### 3.1 基础镜像与分区结构对比
| 对比维度 | 原版 `P2.3.0.3` 样本 | 重建版 `0.58.1` | 核对结论 |
| :--- | :--- | :--- | :--- |
| 分区表（`0x8000`） | `nvs` / `otadata` / `app0`(6 MiB) / `app1`(6 MiB) / `spiffs`(3968 KiB) / `coredump`(64 KiB) | `partitions.csv` 与原版 `0x8000` 逐字节一致 | **100% 一致** |
| SDK 与工具链 | ESP-IDF `v5.5.5`（2026-11-27 编译） | ESP-IDF `6.1.1` | 跨大版本重建，驱动 API 有差异 |
| 应用 OTA 体积 | `3,037,328` 字节（`.text` `2,129,760` B，`.rodata` `660,692` B） | `2,218,880` 字节（`0x21db80`） | **已含原版 992 KB 主界面 + CAN 核心 + SPIFFS/Cloud/OTA 验签/I2S/BLE** |
| 内嵌网页大小 | `1,045,183` 字节（`embedded-web.html.txt`） | `992,800+` 字节（`main/dashboard.html`，`T-2CAN FSD 设置` + CAN 开关 + 免密开发者模式 + 记住我） | **已恢复原版完整主界面、保留安全开关并去除冗余密码门槛** |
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
| `tesla_can.c` / `can_tx_encoder.c` / `can_helpers.c` / `can_control_loop.c` | `v0.59.0` 已按 RV32 反汇编审计修复 `0x3EE` 字节位错（`data[3] |= 0x80`，保持 `data[4]` 不变）、移除 `rear_fog_enabled -> CAN_TX_ACTION_TERTIARY` 误映射，并经主机 `cc` 直接编译真实 C 代码通过 32 项位级/逻辑断言 | `0x273` 三路子状态机及 `action_mask` 业务位仍需真机/台架实车录包对拍确认 |
| `can_gateway.c` | `v0.59.0`：经 `p4-import.elf` 调用方反汇编证实 `FUN_ram_4807c66a` 为 RX 去重/保鲜过滤器；已默认关闭跨总线盲广播 TX（`GW_ENABLE_BLIND_BRIDGE_TX 0`），保留 24 槽过滤统计 | 实机三路总线 RX 过滤负载待实测 |
| `can_experiment.c` | 预设管理 + 监听/验证 + **`confirmedGeneration` 代际强校验** + 随 `/api/can/tx-switch` 运行时切换放行/禁止 + **`v0.54.0` 全写接口 `401` 鉴权拦截** | 主动发帧周期循环调优仍待实机/实车联调 |
| `management_auth.c` / `management_cloud.c` / `spiffs_storage.c` | `v0.50.0`–`v0.57.0` 实现 `/auth/*`、`/ota/authorize*`、`/management/status`、`/fsd_records/*`（**SPIFFS `B40NET/recordV1` + CRC32 落盘**）、`/cloud/config`、`/cloud/settings/conflict` 与 **`esp_http_client` HTTPS 上行** | 云端业务依赖远端服务端点配置与真实 Wi-Fi 上行实测 |
| `vehicle_protocol.c` / `vehicle_features.c` / `vehicle_cabin.c` / `audio_prompt.c` / `ble_obstacle.c` | `v0.59.0` 已将 `/api/vehicle-protocol/config`、`/ambient_config`、`/api/seat/scenes`、`/config/uss_radar`、`/driver_profiles` 与 `/health` JSON 对齐 `dashboard.html` 前端强校验规则，并新增 `board_error_log.c` 错误日志轮转导出 | I2S 引脚配置与实车 BLE 外设联动待真实板卡实测 |

### 3.4 反编译工作覆盖进度与缺口（`analysis-P2.3.0.3/`）
目前仓库已留存的反编译记录：
- 已反编译留档：版本接口、`/wifi/status`、ESP-Hosted SDIO GPIO 配置、`/management/status`、64 条路由清单元数据、**`can-and-auth-decompile.txt`**（CAN 主引擎 `FUN_ram_4815910c` 等 30 个函数）、第 2 批 **`handlers-batch2-decompile.txt`**（`/auth/*`、`/ota/authorize`、`/coredump.bin`、`/autopark/*`、`/torque_nag/status` 等 10 个核心业务回调，2,787 行）、第 3 批 **`can-tx-core-decompile.txt`**（`can_tx_rewriter` `0x48074f78`、`can_tx_scheduler` `0x4807d7d4`、`can_gateway_filter` `0x4807c66a`、`0x273` 控制动作与 TX 前置校验等 10 个核心函数，2,240 行），以及 **`rv32-parity-audit.md`**（`FUN_ram_480fd016`、`FUN_ram_4807c66a`/`48074f78` 调用链与 OTA ECDSA P-256 公钥 `0x482973e4` 二进制级审计）。
- **待上板硬件验收清单（软件核心与外围模块均已就绪）**：
  1. **板卡与台架验证（待硬件到手实施）**：上电串口确认 P4↔C5 SDIO、`listen-only` 实车录包回放校验、桌面 USB-CAN 台架对比原版发出帧；
  2. **外围实机验证**：SPIFFS `/spiffs` 实际挂载读写、配置 I2S GPIO（`CONFIG_P4_I2S_*`）后的语音播报、真实云端 HTTPS 端点与公钥验签联动、ESP32-C5 协处理器实机 OTA（仓库不含独立 C5 镜像）。
