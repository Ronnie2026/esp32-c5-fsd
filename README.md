# ESP32-P4 / ESP32-C5 固件逆向分析与重建工程

> [!CAUTION]
> **高风险安全警告 — 严禁直接刷车 / 上车测试！**
> 1. 当前重建固件（`v0.51.0`）**与原厂参考固件 `P2.3.0.3` 并不功能等价，也不具备同等车控能力**，且尚未在真实 ESP32-P4 + ESP32-C5 硬件上完成端到端联调。
> 2. **`CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX` 安全开关（默认关闭 `n`）**：已在 [Kconfig.projbuild](firmware-rebuild/main/Kconfig.projbuild) 中提供显式编译期开关；默认状态下 `can_bus.c` 强制锁定**纯被动只读监听模式（`TWAI listen-only`）**，并在 `can_bus_transmit()` 与实验入口 `POST /api/can-experiment/start` 阻断发送，彻底杜绝未验证报文发往车辆 CAN 总线。仅在完成逆向验证并在隔离台架调试时才可通过 `idf.py menuconfig` (`CAN bus safety`) 开启。
> 3. 车控相关模块（协议、FSD/AP 辅助功能、座舱、雷达与语音等）目前仅为 **HTTP API 与 NVS 配置骨架**，尚未完成原版 CAN 控制闭环、校验码（CRC / Rolling Counter）、`/auth/login` 鉴权与实车互锁的反编译复原。在完成系统性逆向与台架验证前，**切勿将重建固件当作原版固件刷入车辆控制器**。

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
│   ├── version-decompile.txt / -rv32.txt     # 版本与部分接口反编译文本
│   ├── wifi-status-decompile.txt             # /wifi/status 反编译文本
│   ├── hosted-config-decompile.txt / callers # ESP-Hosted SDIO 配置反编译与调用链
│   ├── management-status-decompile.txt       # 管理状态接口反编译文本
│   └── entry-rv32.asm / version-trace.asm    # 入口与关键汇编追踪片段
└── firmware-rebuild/                         # 基于 ESP-IDF 6.1.1 重建的 C 工程（当前基线 0.51.0）
    ├── README.md                             # 重建工程模块说明与 0.1.0–0.51.0 演进记录
    ├── HANDOFF.md                            # 开发交接文档与构建缓存说明
    ├── CMakeLists.txt / sdkconfig* / partitions.csv
    ├── main/                                 # 33 个 C 源文件及对应头文件 + 内嵌网页
    │   ├── main.c                            # HTTP 服务与 112 个方法+URI 句柄（94 条独立路径）注册入口
    │   ├── dashboard.c / dashboard.html      # 56,370 字节离线管理页
    │   ├── board_* / system_status.* / hosted_diagnostics.* / web_diagnostics.*
    │   ├── management_* / station_uplink.* / wifi_* / firmware_*  # 含 management_auth.* 与 management_cloud.*
    │   ├── can_bus.* / can_recorder.* / tesla_can.* / can_experiment.*
    │   └── vehicle_protocol.* / vehicle_features.* / vehicle_cabin.*
    ├── tools/
    │   ├── build-p4.ps1                      # ESP-IDF 6.1.1 构建与分区/镜像校验脚本
    │   ├── pc_simulator.py                   # PC 无硬件 HTTP + CAN 调试模拟器（/ 与 /sim）
    │   └── verify_ota_manifest.py            # OTA 清单离线核对工具
    └── artifacts/                            # 0.1.0 ~ 0.51.0 已校验归档构建产物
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

## 3. 原版 BIN (`P2.3.0.3`) 与重建版 (`0.51.0`) 对比与反编译缺漏审计

### 3.1 基础镜像与分区结构对比
| 对比维度 | 原版 `P2.3.0.3` 样本 | 重建版 `0.51.0` | 核对结论 |
| :--- | :--- | :--- | :--- |
| 分区表（`0x8000`） | `nvs` / `otadata` / `app0`(6 MiB) / `app1`(6 MiB) / `spiffs`(3968 KiB) / `coredump`(64 KiB) | `partitions.csv` 与原版 `0x8000` 逐字节一致 | **100% 一致** |
| SDK 与工具链 | ESP-IDF `v5.5.5`（2026-11-27 编译） | ESP-IDF `6.1.1` | 跨大版本重建，驱动 API 有差异 |
| 应用 OTA 体积 | `3,037,328` 字节（`.text` `2,129,760` B，`.rodata` `660,692` B） | `1,173,520` 字节（`0x11e810`） | **尚差约 `1.86 MB` 代码与资产未复原** |
| 内嵌网页大小 | `1,045,183` 字节（`embedded-web.html.txt`） | `56,370` 字节（`main/dashboard.html`） | 当前仅覆盖基础管理与诊断界面，车控/云端/自动泊车等 UI 尚未合入 |
| C5 协处理器镜像 | LineFlash 中未扫描到独立 ESP32-C5 标准镜像 | 未包含 C5 固件 | 依赖板卡预置兼容 ESP-Hosted 协处理器固件 |

### 3.2 HTTP 路由覆盖对比
1. **`route-inventory.tsv` 与 `.rodata` 全量路由对照**：`v0.51.0` 新增 `management_cloud.c`（补齐 `/management/status`、`/reboot/status`、`/fsd_records/clear`、`/fsd_records/subtotal/reset`、`GET/POST /api/dnd/seat-alert`、`/cloud/status`、`/cloud/enabled`、`/cloud/developer`、`/cloud/test`、`/cloud/upload`、`/cloud/settings/restore` 共 12 个句柄）。当前 `route-inventory.tsv` **`64/64`（100%）** 且原版 `.rodata` 提取的 **`65/65`（100%）** 路由已在 [main.c](firmware-rebuild/main/main.c) 全量注册（共 `112` 个方法+URI 句柄 / `94` 条独立路径）。
2. **注意“路由注册 100%”不等于“后端业务 100% 复原”**：其中 `/cloud/*` 与 `/autopark/control` 等仍为状态/安全桩，尚未连接远端云服务与实车自动泊车闭环。

### 3.3 车控 / CAN / 硬件模块实装程度审计
| 模块文件 | 当前实际状态 | 安全与功能缺口 |
| :--- | :--- | :--- |
| `management_*`, `wifi_*`, `board_*`, `system_status.c`, `firmware_*` | 已按反编译结果重写 C 逻辑 | **尚未在真实 P4+C5 板卡联调验证**（如 SDIO 链路、OTA 回退、RTC 故障留存、C5/Madrid 联调） |
| `can_bus.c` | 3 路 TWAI 驱动 + 3 套 `.rodata` 引脚表 + Listen-Only 自动探测 + 总线代际计数 `can_bus_generation()` + `Kconfig` 发帧开关 | **默认通过 `CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX=n` 锁定 `listen-only` 并阻断 `can_bus_transmit()`**，直至完成原版发帧/校验反编译与台架验证 |
| `can_recorder.c` | PSRAM CAN 帧缓冲与 CSV 导出 | 依赖实车/模拟器输入验证 |
| `tesla_can.c` | `v0.51.0` 已按 Ghidra `FUN_ram_4815910c` / `FUN_ram_4805803c` / `FUN_ram_4811f5c2` / `FUN_ram_48128e64` 1:1 对齐 **`0x118`、`0x31A`、`0x273`、`0x3F5`（500ms 转向灯掩码）、`0x399`（HOS/AP 状态与校验和）、`0x3A1`（`0xC0` 校验和与标志位）、`0x389`、`0x2BA`、`0x293`、`0x286`** | 网关转发过滤及底层 CAN TX 帧编码仍待继续反编译对齐 |
| `can_experiment.c` | 预设管理 + 监听/验证 + **`confirmedGeneration` 代际强校验**（默认 `CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX=n` 时 `/start` 固定返回 `403 can_tx_locked_listen_only`） | 原版写操作路由全量权限中间件接入尚待进一步对齐 |
| `management_auth.c` / `management_cloud.c` | `v0.50.0`–`v0.51.0` 实现 `/auth/login`（防爆破锁定 + `P4SID` HttpOnly Cookie）、`/auth/status`、`/api/auth/settings`、`/ota/authorize*` 及 `/management/status`、`/reboot/status`、`/fsd_records/*`、`/api/dnd/seat-alert`、`/cloud/*` 持久化接口 | `/cloud/*` 远端上行协议及全路由全局拦截中间件尚未与原版逐行串接 |
| `vehicle_protocol.c` / `vehicle_features.c` / `vehicle_cabin.c` | 配置持久化 + `/torque_nag/status` 接入 `0x399` 实时新鲜度/校验和阻塞原因 + `/autopark/*` 状态与安全锁 | **仍无 CAN TX 控制闭环**；原版 **BLE 避障**、**音频/TTS**、**FSD/AP/扭矩消除/后雾灯/座椅/氛围灯/USS 雷达** 控制状态机及 CAN TX 编码仍待逆向补全 |

### 3.4 反编译工作覆盖进度与缺口（`analysis-P2.3.0.3/`）
目前仓库已留存的反编译记录：
- 已反编译留档：版本接口、`/wifi/status`、ESP-Hosted SDIO GPIO 配置、`/management/status`、64 条路由清单元数据、**`can-and-auth-decompile.txt`**（CAN 主处理引擎 `FUN_ram_4815910c` 等 30 个函数），以及第 2 批 **`handlers-batch2-decompile.txt`**（`/auth/login`、`/auth/status`、`/ota/authorize`、`/coredump.bin`、`/autopark/*`、`/torque_nag/status`、`/rear_fog/runtime`、`/api/can-experiment/start` 与 `/source/confirm` 共 10 个核心业务回调，2,787 行）。
- **尚未完成 C 语言还原的其余反编译缺口**：
  1. 原版 CAN 网关白名单过滤、TX 报文编码、CRC8/Checksum 与 Rolling Counter 算法（`FUN_ram_4811f5c2`、`FUN_ram_48128e64`、`FUN_ram_48157588`、`FUN_ram_4807941c` 等已导出至 `can-and-auth-decompile.txt`，待逐一解读落盘）；
  2. FSD 自动激活、Autopilot、扭矩提示（`torque_nag`）、Autopark、后雾灯、限速偏移等全部安全敏感控制状态机；
  3. 蓝牙（NimBLE/BLE）、语音提示（WAV/PCM/TTS）、SPIFFS 文件读写、`B40NET/recordV1` 存储格式；
  4. `/auth/login`（`FUN_ram_480d4d52` 已导出，待转译实装）、`/ota/authorize` 与清单验签、Madrid（ESP32-C5）在线协同升级协议及云同步 `/cloud/*`。
