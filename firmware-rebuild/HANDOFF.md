# ESP32-P4 固件重建交接

## 从这里继续

每完成一个模块，验证后立即更新本交接。记录改动、镜像路径和哈希、已验证与待验证事项，以及下一步入口。若额度即将用尽，先记录当前工作区状态和仍在运行的任务，再开始下一步。

最近完成的是 **0.59.0 RV32 二进制级反汇编审计、CAN 高危缺陷修复、P0 JSON 全对齐、P1 错误日志落盘导出与主机原生 C + ESP-IDF 6.1.0 真实编译验证**。此前已从空目录验证 0.32.0 能离线构建，结果见 [ESP32-P4 离线空目录构建](#esp32-p4-离线空目录构建)。

目标是把 P2.3.0.3 的已确认功能逐个重建成可维护的 ESP-IDF 工程，按功能组产出可校验的 ESP32-P4 镜像。当前工作区完成 **0.59.0**（基于上游 `main` `v0.58.1`），**已完成本机 `cc` 编译真实 C 模块单测（32 项）+ Python 离线回归（147 项）+ macOS ESP-IDF v6.1.0 `idf.py build` 真实固件编译通过**；尚未在真实 ESP32-P4 + ESP32-C5 硬件与实车/台架总线联调。

- 工作目录为 `C:\Users\benbe\Documents\ChatGPT\esp32`。源码在 `firmware-rebuild\main`，从 `main.c`、`dashboard.html` 和 [README](README.md) 开始。
- Ghidra 项目为 `analysis-P2.3.0.3\P4-Firmware-RV32.gpr`，程序名为 `p4-import.elf`。目录中还有七个原始段、提取的网页及版本路由的反编译和指令追踪记录。
- 原始素材在 `reference-firmware`，包含 3,037,328 字节的 OTA 和 16,777,216 字节的 LineFlash。保留原件，重建产物归档在工程的 `artifacts`。
- 本地工作目录仍使用原有的 `master` 工作区。已从 GitHub 读回并校验 0.40.0 的公开源码提交 `5e00ebbe4446e700af98e9dab214c2fbc473f42c`。后续可从该分支检出 `firmware-rebuild`，本地的原始研究素材和二进制归档仍在当前工作区。[GitHub 源码分支](https://github.com/Ronnie2026/esp32-c5-fsd/tree/codex/esp32-p4-rebuild/firmware-rebuild)

## 已通过的基线

| 项目 | 0.58.1 的结果 |
| --- | --- |
| [应用镜像](artifacts/0.58.1/firmware.bin) | `2,218,880` 字节（`0x21db80`，占用 `app0` 35%，余 `0x3e2480` / 65%），SHA-256 `2B787F67090CB1FDD0ED6B3A6FD3EDA5DA23D2452365006C7139FA92CAFAD6A7` |
| [合并镜像](artifacts/0.58.1/firmware.factory.bin) | `0x22db80` 字节，SHA-256 `BC8C5AA19BE3D8814196F96941CA6F34DDFDAC54F4931726B20BABD291D4E397` |
| [分区表](artifacts/0.58.1/partitions.bin) | 与原版 `0x8000` 逐字节一致，SHA-256 `6731888B421C3946DAC16356659877021E0F46DBD1C55ABAFA17989EB7265387` |
| 前端主界面嵌入与浏览器实测 | [dashboard.html](main/dashboard.html)（`T-2CAN FSD 设置` + `#canTxSafetyBar` + 开发者模式免密 + 安全声明「记住我」），内置浏览器全量复核通过（**0 Console Error / 0 HTTP >= 400**） |
| 离线测试套件 | `test_can_parity.py` (41) + `test_can_control_loop.py` (41) + `test_can_helpers_and_gw.py` (33) + `test_peripherals_v057.py` (29) = **144/144 全过** |

### v0.59.0 二进制深度审计、CAN 可靠性修复、P0/P1 落地与真实编译验证（2026-12-07）

1. **RV32 二进制级核查与可信度审计（[rv32-parity-audit.md](../analysis-P2.3.0.3/rv32-parity-audit.md)）**：
   - 使用 `riscv32-esp-elf-objdump` 直接反汇编 `p4-import.elf` 确认：
     1. **`0x3EE` 位级缺陷修复（[can_helpers.c](main/can_helpers.c) + [test_can_helpers_and_gw.py](tools/test_can_helpers_and_gw.py)）**：`FUN_ram_480fd3d8` 中 `uStack_f0 |= 0x00400080` 按小端序作用于 `data[3] |= 0x80` 与 `data[5] |= 0x40`，`data[4]` 保持原值；原 `can_helpers.c` 误置 `data[4] |= 0x80` 且漏置 `data[3]` bit7，现已修正。
     2. **网关跨总线盲转发风险清除（[can_gateway.c](main/can_gateway.c)）**：扫描全代码段确认 `FUN_ram_4807c66a` 仅有两个调用方（`0x4812857a`、`0x481598f6`），本质为 RX 去重与 `2500ms` 保鲜过滤器；已将 `GW_ENABLE_BLIND_BRIDGE_TX` 设为 `0` 默认禁用盲广播 TX，防止开启 TX 后在共享 ID 上产生总线冲突或回环风暴。
     3. **车控位掩码误映射清除（[can_control_loop.c](main/can_control_loop.c)）**：移除毫无二进制依据的 `rear_fog_enabled -> CAN_TX_ACTION_TERTIARY` 映射，仅允许由已核实的状态条件驱动并保持严格门控。
     4. **OTA 信任根停点闭合（`0x4816cf80..0x4816d146`）**：确认原版在 `.rodata @ 0x482973e4` 硬编码 `179` 字节 ECDSA P-256 公钥并调用 `mbedtls_pk_verify(SHA256)` 验签；默认服务源为 `https://119.28.188.189:8443` / `https://gjht.jzgmgw.com`。
2. **P0（C 固件后端 JSON 与 [dashboard.html](main/dashboard.html) 校验逻辑 1:1 对齐）**：
   - [vehicle_protocol.c](main/vehicle_protocol.c)：补齐 `formatVersion: 4`、`architecture` (`1|2`)、`cachedArchitecture`、`active`、`resolved` 嵌套字段与 `revision` 冲突校验。
   - [vehicle_cabin.c](main/vehicle_cabin.c)：`cfg_v2` NVS 持久化扩展；`/ambient_config` 补齐 `zones[6]`、`welcome*` (7 键)、`blindSpot*` (5 键)、`available`/`blockedReason`/`persistence`；`/api/seat/scenes` 修正默认槽位为 `occupiedSlot: 5 / emptySlot: 6`；`/config/uss_radar` 严格对齐前端范围校验；`/driver_profiles` 补齐 `drivers[]`。
   - [web_diagnostics.c](main/web_diagnostics.c)：`GET /health` 接入 `board_temperature_read()`，输出 `tempValid`、`tempLevel`、`chipTempCx10` 与系统 `level`。
3. **P1（错误日志环形缓存、SPIFFS 双文件轮转与网页导出）**：
   - 新增 [board_error_log.h](main/board_error_log.h) 与 [board_error_log.c](main/board_error_log.c)，接入 [CMakeLists.txt](main/CMakeLists.txt) 与 [main.c](main/main.c)：
     - 包装 `esp_log_set_vprintf()`，仅在非 ISR、非重入条件下过滤 `W (`/`E (` 写入 `16 KiB` RAM 环形缓存，由独立 `4096 B` 栈后台任务异步落盘至 `/spiffs/error.log`（`64 KiB` 上限，轮转 `/spiffs/error.log.1`）。
     - 注册 `GET /api/logs/errors`（支持 `?download=1` 附件下载，SPIFFS 无文件时回退 RAM 缓存）与鉴权保护的 `POST /api/logs/errors/clear`。
4. **真实验证证据（2026-12-07 macOS）**：
   - **主机原生 C 单元测试（[test_c_native_parity.py](tools/test_c_native_parity.py)）**：`cc -std=c11 -Wall -Wextra -Werror` 直接编译真实 `can_tx_encoder.c`、`can_helpers.c`、`can_gateway.c`、`board_error_log.c`，**32 项原生 C 断言 + 4 项 P0/P1 schema 检查全过**。
   - **离线回归测试**：`test_can_parity.py` (`41`) + `test_can_control_loop.py` (`41`) + `test_can_helpers_and_gw.py` (`32`) + `test_peripherals_v057.py` (`29`) + `test_c_native_parity.py` (`36`) = **179/179 全过**。
   - **ESP-IDF v6.1.0 真实编译**：同步修复 [board_boot.c](main/board_boot.c) GCC 15 `-Werror=format-truncation`（`format_session` 缓冲区 `512 -> 640`），`idf.py set-target esp32p4 && idf.py build` 成功产出 `build/p4_status_rebuild.bin`（`0x21ec70` = `2,223,216` 字节，余 `65%`，SHA-256 `04C7F47BDFD2E9426BF736310829A03A7567B771AB515DF4E4B7C4AE9C93DADA`），分区表与 `releases/v0.58.1/partitions.bin` SHA-256 一致（`6731888B...`），`sdkconfig` 中 `# CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX is not set`（默认纯 `listen-only`）。
   - **Ghidra 12.2 深度反编译、零 404 路由补齐与 FSD 激活确认子机移植（同日续做）**：
     - 安装本机 Ghidra 12.2 并只读导出 FSD 激活/DND/缺失路由反编译归档（`fsd-activation-dnd-decompile.txt`、`fsd-dnd-deep-decompile.txt`、`fsd-state-machines-decompile.txt`、`dnd-core-mask-decompile.txt`、`missing-routes-decompile.txt`、`route-handlers-decompile.txt`），同步更新 [rv32-parity-audit.md](../analysis-P2.3.0.3/rv32-parity-audit.md) 第 6 节。
     - 补齐 11 条缺失/别名 HTTP 路由：[management_auth.c](main/management_auth.c)（`POST /auth/logout`、`GET /device/identity`）、[can_bus.c](main/can_bus.c)（`/api/can/country7ff`）、[management_cloud.c](main/management_cloud.c)（`GET /cloud/settings/conflicts` 及 `/fsd_records`、`/live`、`/clock`、`/server/config`、`/server/status`、`/server/sync`、`/server/test`）并在 [main.c](main/main.c) 注册（`max_uri_handlers = 144`）。
     - [can_control_loop.c](main/can_control_loop.c) 与 [vehicle_features.c](main/vehicle_features.c) 接入 `fsd_activation_enabled` 总控门控、补全 `/torque_nag/status` 26+ 项字段契约，并移植 `FUN_ram_4811d968` 的 `0x3C2` 激活确认子机（`IDLE/ARMING/CONFIRMING/RETRY_PENDING/CONFIRMED/COOLDOWN`）。
5. **仍待实机/台架验证项**：
   - 真机上电串口检查（P4↔C5 SDIO 链路、SPIFFS 挂载读写、RTC/NVS、真实温度传感器读数）；
   - `listen-only` 实车 CAN 录包回放 & 双板 USB-CAN 分析仪台架报文对拍（含 `0x273` 三路子状态机与 `action_mask` 实车触发确认）；
   - 配置真实 I2S GPIO（当前 `-1`）、BLE 避障输入源、云端 `https://` 端点与 `p4_ota_sec/pub_pem` 公钥（可在 NVS 注入 `0x482973e4` 公钥）以及实机网页浏览器与 C 固件端到端验证。

### v0.58.1 UI 免密/记住我、模拟器对齐与跨机接续指南（2026-12-06）

1. **本轮改动与实测结论**：
   - **开发者模式免密解锁（[dashboard.html](main/dashboard.html)）**：改造 `commercialOpenUnlock()` 与 `commercialUnlock()`，点击「开发者模式」直接进入 `开发者模式已解锁` 视图，不再弹出密码框。
   - **安全声明左下角「记住我」（[dashboard.html](main/dashboard.html)）**：在 `#legalNotice` 的 `.legalActions` 左下角加入 `#legalRememberMe`（「记住我」），勾选或确认后持久化至 `localStorage['t2can-legal-remember-v1']`，浏览器刷新实测自动跳过弹窗。
   - **PC 模拟器 7 项响应结构全对齐（[pc_simulator.py](tools/pc_simulator.py)）**：补全 `/api/auth/settings`、`occupiedSlot: 5 / emptySlot: 6`（`/api/seat/scenes`）、`/health` & `/status_fast` 温度字段（`41.5 °C`）、`/config`、`vehicle_protocol`（`formatVersion: 4`）、`/driver_profiles`、`/config/uss_radar`、`/ota/slot` 与 `/ota/online/status`。浏览器复核设备温度、车型协议、驾驶员、座椅位置、Madrid 固件、登录验证全数无报错（0 Console / 0 HTTP >= 400）。
2. **另一台电脑明天直接接续命令**：
   ```powershell
   # 1) 拉取最新代码
   git clone https://github.com/Ronnie2026/esp32-c5-fsd.git   # 若已克隆则执行: git pull origin main
   cd esp32-c5-fsd\firmware-rebuild

   # 2) 运行 144 项离线回归测试
   python .\tools\test_can_parity.py
   python .\tools\test_can_control_loop.py
   python .\tools\test_can_helpers_and_gw.py
   python .\tools\test_peripherals_v057.py

   # 3) 启动本地调试模拟器并预览 UI（http://127.0.0.1:8080/ 与 /sim）
   python .\tools\pc_simulator.py --port 8080

   # 4) 在 ESP-IDF 6.1.1 环境下重编 ESP32-P4 固件
   idf.py set-target esp32p4 ; idf.py build
   # 或在已配好 Ninja 缓存的机器上执行:
   .\tools\build-p4.ps1 -OutputDirectory .\artifacts\new-build
   ```
3. **截至 `v0.58.1` 尚未完善的明日待办清单（按优先级排序）**：
   - **P0（纯软件，明天优先做）：C 固件真机后端 JSON 字段与原版「T-2CAN FSD 设置」UI 1:1 对齐**
     - 目前仅 `pc_simulator.py` 已对齐以下 7 处响应结构；ESP32-P4 固件 C 代码仍为早期精简字段，需同步补全以免真机页面提示读取/格式错误：
       1. [vehicle_protocol.c](main/vehicle_protocol.c)：补齐 `formatVersion: 4`、`cachedArchitecture` 与 `active`/`resolved` 嵌套字段；
       2. [vehicle_cabin.c](main/vehicle_cabin.c)：`/driver_profiles` 补 `drivers[]`、`/api/seat/scenes` 确保 `occupiedSlot`/`emptySlot` 默认落入 `5..9` 或 `255`、`/config/uss_radar` 补 `gearUss*` 字段、`/ambient_config` 对齐原版高级设置字段（解决 `安全驾驶功能 -> 高级设置` 长期显示“正在读取设置”）；
       3. `GET /health`：补齐 `tempValid`、`tempLevel`、`chipTempCx10` 字段，确保真机主页「设备温度」卡片直接显示温度而非“读取失败”。
   - **P1（纯软件）：普通错误日志落盘与网页导出**
     - `ESP_LOGW`/`ESP_LOGE` 目前仅走串口（RAM/文件文本日志缓存区目前为 `0` B；仅 Coredump 占 `64 KiB` Flash、CAN 录制占 `320 KiB` PSRAM、Web 诊断占 24 条 RAM）。`spiffs` 分区（`3,968 KiB`）当前仅用 `40` B，剩余超过 `3.8 MiB`，可直接挂载 `esp_log_set_vprintf()` 做 `16 KiB` RAM 环形缓存 + `/spiffs` `64–128 KiB` 双文件轮转（`error.log` / `error.log.1`）并提供网页下载入口。
   - **P2（按需扩展）：遥测微调与中文语音 PCM 资产**
     - `/torque_nag/status` 中的 `observedTorqueCentiNm` / `targetTorqueCentiNm` 目前为 `0` 占位；[audio_prompt.c](main/audio_prompt.c) 目前为方波提示音，若需真人语音可替换为 PCM/WAV 资产。
   - **硬件到手后必做（硬件与台架联调）**：
     - 配置真实 `P4_I2S_BCLK/WS/DOUT_GPIO`（当前 `-1`）、对接 BLE 避障扫描输入源（P4 无内置射频，需经 C5 或外部串口）、核对板卡预置 ESP32-C5 协处理器固件、注入实际云端 `https://` 与 NVS 验签公钥（`p4_ota_sec/pub_pem`）；
     - 依次执行上电串口检查（SDIO/TWAI 引脚/SPIFFS/OTA 回退）、`listen-only` 实车 CAN 录包回放、桌面 USB-CAN 分析仪双板发帧时序对拍。
   - **二进制发布产物**：`v0.58.1` 编译产物已同步保存至根目录 `../releases/v0.58.1/` 并打好 Tag `v0.58.1`，另一台电脑 `git pull` 后可直接刷写调试。

#### v0.58.0 原版「T-2CAN FSD 设置」UI 集成交接（2026-12-06）

- 将 [embedded-web.html.txt](../analysis-P2.3.0.3/embedded-web.html.txt) 完整迁入 [dashboard.html](main/dashboard.html)，并在顶部保留 `#canTxSafetyBar`（调用 `GET/POST /api/can/tx-switch`，默认 `listen-only` 只读）。
- 同步更新 [pc_simulator.py](tools/pc_simulator.py) 补齐 `/device/identity` 等接口并经内置浏览器实测 `http://127.0.0.1:8080/` 主界面渲染正常。

#### v0.57.0 外围扩展模块补全交接（2026-12-06）

1. **本轮完成项（补齐 Item 2 非 CAN 外围模块）**：
   - **SPIFFS + `B40NET/recordV1` 持久化（[spiffs_storage.c](main/spiffs_storage.c)）**：挂载 `partitions.csv` 的 `spiffs` 分区（`/spiffs`），实现带 `CRC32` 校验的 `B40NET/recordV1` 持久化记录文件，接入 `/fsd_records/clear`、`/fsd_records/subtotal/reset` 与 `/management/status`。
   - **`/cloud/*` 远端 HTTPS 协议完善（[management_cloud.c](main/management_cloud.c) + [main.c](main/main.c)）**：补齐 `.rodata` 中的 `GET/POST /cloud/config` 与 `GET /cloud/settings/conflict`，升级 `/cloud/test`、`/cloud/upload`、`/cloud/settings/restore` 使用 `esp_http_client` + `esp_crt_bundle_attach` 执行真实 HTTPS 通信。
   - **OTA 独立验签与 Madrid 状态（[firmware_manifest_verify.c](main/firmware_manifest_verify.c) + [firmware_online_status.c](main/firmware_online_status.c)）**：实现 `mbedtls_pk_verify` 清单签名校验（公钥可选配置于 NVS `p4_ota_sec/pub_pem`）与 `madridSupported` / `madridPreinstalled` / `madridState` 状态追踪。
   - **I2S 语音提示与 BLE 避障（[audio_prompt.c](main/audio_prompt.c) + [ble_obstacle.c](main/ble_obstacle.c) + [vehicle_cabin.c](main/vehicle_cabin.c)）**：实现 `esp_driver_i2s` 标准模式 PCM 提示音播放（GPIO 默认 `-1` 安全不冲突）与 BLE 避障距离/RSSI 告警状态机，均同步至 `/api/voice/config` 与 `/config/ble_obstacle`。
   - **管理页外围扩展面板（[dashboard.html](main/dashboard.html)）**：新增外围模块与存储状态面板（SPIFFS / 云端 / BLE / 语音 / 核心闭环一键查询与测试）。

#### v0.56.0 CAN 核心拼图闭合交接（2026-12-06）

1. **本轮闭合的最后 3 块 CAN 核心拼图**：
   - **网关跨总线主动转发（[can_gateway.c](main/can_gateway.c) + [vehicle_cabin.c](main/vehicle_cabin.c)）**：在 24 槽过滤后入静态队列 `gw_fwd_queue` 由 `can_gw_task` 消费，按 `vehicle_cabin_gateway_enabled() && can_bus_tx_allowed() && !can_bus_is_quiesced()` 门控，将共享白名单帧（`0x679`/`0x145`/`0x255`/`0x39B`）精准转发到其余在线且含同 ID 槽位的总线，并在 `GET /gateway/status` 暴露 `forwardedTx` / `forwardBlocked` / `forwardFailed`。
   - **`0x273` 三路子状态机与 100ms 周期调度（[can_control_loop.c](main/can_control_loop.c)）**：实现 `evaluate_0x273_substates()` 覆盖 `action_a`（`FUN_ram_480c7882`，500ms 保持）、`action_b`（`FUN_ram_48107100`，250ms 边沿翻转 + 2000ms 保持 + 500ms 消抖）与 `action_c`（`FUN_ram_4811667c`，Drive + `0x3A1` 校验和 + 250ms 保持）；实现 `run_periodic_scheduler()` 在 `2000ms` 保持窗内每 `100ms` 周期重发缓存的 7 路候选帧并同步递增 `0x3A1` 种子 Rolling Counter 与 `0xC0` 校验和。
   - **3 个辅助 CAN 处理器与遥测接入（[can_helpers.c](main/can_helpers.c) / [can_helpers.h](main/can_helpers.h)）**：实现 `can_helper_3ee_process()`（`0x257` 12-bit 有符号转角/速度、`0x2F8`/`0x39B`/`0x399` 限速 ×5、`0x045` 拨杆、`0x3EE`/`0x3E8` 速度偏移改写）、`can_helper_255_process()`（`0x255`/`0x12B` 4 字节捕获）与 `can_helper_346_process()`（`0x346` 3 次连续采样消抖映射 `1..4`），并在 [vehicle_features.c](main/vehicle_features.c) 的 `/torque_nag/status` 暴露 `steeringAngleDeciDeg`、`periodicTxCount`、`helperTxCount`、`subStateMask`、`speedLimitKph`、`state346`。

#### v0.55.0 核心车控闭环交接（2026-12-06）

1. **本阶段聚焦与完成项（专攻核心 CAN 车控闭环）**：
   - **`can_bus.c` RX Tap 扩容**：`MAX_RX_TAPS` 从 `4` 扩至 `8`，确保 `can_recorder`、`can_gateway`、`can_experiment`、`tesla_can`、`can_control_loop` 5 个只读监听回调无静默丢弃。
   - **`can_gateway.c/.h`（对齐 `FUN_ram_4807c66a`）**：实现 3 路总线 x 8 槽（共 24 槽）精确槽位映射 `can_gateway_slot_for()`、`2500ms` 帧新鲜度拦截（`staleDropped`）、总线级与单槽单调时间戳防重放/去重（`dupDropped`），并在 `GET /gateway/status` 实时暴露。
   - **`vehicle_features.c/.h`**：新增只读开关快照接口 `vehicle_features_get_flags()` 供车控任务无锁消费，并在 `GET /torque_nag/status` 暴露实时闭环遥测字段（`controlArmed`、`sessionEpoch`、`rewrittenCount`、`txSubmittedCount`、`txBlockedListenOnly`、`lastTxSeq`、`controlBlockReason`）。
   - **`can_control_loop.c/.h`（对齐 `FUN_ram_4811d176` + `FUN_ram_4807d7d4` + `FUN_ram_480c7882`/`48107100`/`4811667c`）**：
     - ISR 回调 `can_control_rx_tap` 只入静态 FreeRTOS 队列（depth 16），不在中断内发帧或阻塞。
     - 独立 FreeRTOS 任务 `can_ctrl_task` 消费候选帧（`0x350`/`0x439`/`0x43A`/`0x3C2`/`0x102`/`0x36B`/`0x3A1`）及反馈帧（`0x229`/`0x249`/`0x3C2`），执行安全前置预检：急停 quiesce 校验、NVS `tx_enabled` 开关校验、3 路总线代际在线、5000ms 抑制冷却 `can_control_trigger_inhibit()`、挡位必须为 Drive（`gear == 4` 且 `<300ms`）、DAS `0x399` 校验和合法且 `<500ms`；退防时递增 `session_epoch`，放行时生成 24-bit 递增序列号 `((mask << 24) | seq24)` 并调用 `can_tx_submit_rewritten()`。
     - 由 [main.c](main/main.c) `can_control_loop_init()` 在启动时挂载运行。
2. **下一阶段入口（硬件到手后 4 步验收）**：
   - 第一步（不上车）：备份原厂 Flash，刷入 `v0.55.0`（默认 `listen-only` 不发帧），截取串口日志核对 P4↔C5 SDIO（ESP-Hosted 3.0.10）、AP/OTA 回退与 3 路 TWAI 引脚探测。
   - 第二步（不发帧录包）：用 `listen-only` 模式录入实车/原版板卡的挂挡、转向、AP/FSD、扭矩提示原始 CAN 帧，核对 `tesla_can.c` 解码及 `/torque_nag/status` `controlBlockReason`。
   - 第三步（台架对比）：在桌面 USB-CAN 分析仪喂入模拟帧，开启管理页 `CAN 发送开关`，比对原版板与重建板发出帧内容与时序。
   - （外围非核心模块 BLE / 语音 TTS / 完整原厂网页 UI / `/cloud/*` 按本次聚焦策略延后，待核心车控实机验证稳态后再决定是否补齐。）

#### v0.48.0–v0.54.0 阶段交接（2026-12-06）

1. **已完成模块与安全对齐（`0.48.0`–`0.54.0`）**：
   - **Ghidra 反编译存档（`analysis-P2.3.0.3/`）**：`can-and-auth-decompile.txt`（30 个 CAN/鉴权核心函数）、`handlers-batch2-decompile.txt`（2,787 行，`/auth/*`、`/ota/authorize*`、`/coredump.bin`、`/autopark/*`、`/torque_nag/status`）、`can-tx-core-decompile.txt`（2,240 行，`FUN_ram_48074f78` 等 10 个核心 TX/网关函数）。
   - **安全发帧默认关闭 + 运行时开关（`0.48.0` / `0.52.1`）**：`CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX` 默认 `n`（TWAI `listen-only`），同时支持管理页与 `GET/POST /api/can/tx-switch`（NVS `p4_can/tx_enabled`）运行时一键切换 `listen-only` / `normal`。
   - **全路由与 RX 解码对齐（`0.49.0`–`0.51.0`）**：`route-inventory.tsv`（`64/64`）与 `.rodata`（`65/65`）100% 注册（`114` 句柄 / `95` 路径）；`tesla_can.c` 对齐 `0x118`/`0x31A`/`0x273`/`0x3F5`/`0x399`/`0x3A1`/`0x389`/`0x2BA`/`0x293`/`0x286` 代际/时效/校验和；补齐 `management_auth.c` 与 `management_cloud.c`。
   - **网关过滤、TX 重编码与全写接口鉴权（`0.53.0`–`0.54.0`）**：
     - `can_gateway.c/.h`：对齐 `FUN_ram_4815910c` 三路白名单并接入 `/gateway/status`。
     - `can_tx_encoder.c/.h`：对照 `FUN_ram_48074f78` 实现 `can_tx_rewrite_frame()`（Bus 0: `0x350`/`0x439`/`0x43A`；Bus 1: `0x3C2`/`0x102`/`0x36B`/`0x3A1` 含 bit0 锁、`0xC0` 校验和、4-bit Rolling Counter 回绕与无变更拦截）及双锁守门 `can_tx_submit_rewritten()`。
     - 全写接口鉴权拦截：`can_experiment.c`、`can_bus.c`（`can_pin_layout_handler` 与 `can_tx_switch_handler`）、`vehicle_features.c`、`vehicle_cabin.c`、`vehicle_protocol.c` 均已串联 `management_auth_is_authenticated(request)`（未认证返回 `401 auth_required`）。
2. **下一阶段入口（待做清单）**：
   - 将 `FUN_ram_4807d7d4`（CAN TX 周期调度器）、`FUN_ram_4807c66a`（跨总线主动转发调度）与 `0x273` 等车控动作继续从 `can-tx-core-decompile.txt` 转译接入 `vehicle_features.c` / `vehicle_cabin.c`，全量通过 `can_tx_submit_rewritten()` 与运行时开关门控。
   - 补齐 BLE 避障、TTS/音频提示、`B40NET/recordV1` 存储及 `/cloud/*` 远端协议。
   - 上板实机四阶段验证（SDIO P4↔C5、管理热点自动关停恢复、TWAI `listen-only`→`normal`、OTA 双槽回退）。

#### 历史基线记录（0.40.0）

| 项目 | 0.40.0 的结果 |
| --- | --- |
| [应用镜像](artifacts/0.40.0/firmware.bin) | SHA-256 `56CACCD96EDAC7850EACDD0ED563441FCA3386DB7C90BA6BF683BFFC64524EE4` |
| [合并镜像](artifacts/0.40.0/firmware.factory.bin) | SHA-256 `F350722B879C502E94D068C727A1729CFC8EDA38E2E88B5607BFFBFDF8FD9097` |
| [镜像校验](artifacts/0.40.0/image-info.txt) | 芯片 ID 18、ESP32-P4 rev 3.1、应用构建版本 0.40.0，镜像校验和及内部哈希有效 |
| 合并布局 | 引导程序 `0x2000`，原版分区表 `0x8000`，初始 OTA 元数据 `0xe000`，应用 `0x10000` |
| Wi-Fi 配网存储状态 | 本机 C 模拟和 Chromium 测试通过。镜像内网页与源码一致 |

已有模块包括管理热点、C5 的 ESP-Hosted SDIO 通信配置、Wi-Fi 配网和自动重连、系统诊断、CPU 采样、任务快照、RTC 复位历史和本地 OTA。当前网页提供版本查询、诊断、Wi-Fi 配网、管理热点改密和本地 OTA。设备尚未刷入重建镜像。实际 P4/C5 通信、RTC 保留及 OTA 分区切换仍需上板验证。

## 如何重编

使用 ESP-IDF 6.1.1、ESP-Hosted 3.0.10 和原生 Ninja。干净的 ESP-IDF 环境可在 `firmware-rebuild` 中运行 `idf.py set-target esp32p4` 和 `idf.py build`。Windows 上先前的 PlatformIO/SCons 构建遇到 GCC 响应文件报错，已验证的本机构建直接跑 Ninja。

下面从工作目录运行，前提是本机原生 Ninja 缓存仍在。脚本默认使用 `$env:TEMP\p4-idf-rebuild-041`，也可传入 `-ScratchDirectory`。如果缓存不存在，使用上一段的 ESP-IDF 构建入口重建。

```powershell
.\firmware-rebuild\tools\build-p4.ps1 -OutputDirectory .\firmware-rebuild\artifacts\new-build
```

已有缓存的 `sdkconfig.p4` 优先于默认配置。若改动 Kconfig，实际构建配置也需要随之更新。脚本会核对关键配置、版本、镜像校验和、参考分区表、合并偏移和网页内容，然后将产物写入新目录。

## 此前的分析停点

以 **0.32.0** 为基线时，已定位原版在线清单的 HTTPS 入口。Ghidra 的 `0x48098d8e` 检查服务地址使用 `https://`，并拒绝带路径、查询、片段或用户信息的来源。清单接收函数 `0x480b626c` 使用的 `0x481c3944` 可由内部日志确认是 `esp_http_client_init`。实际配置的信任根和独立清单签名仍待确认。

续做时先打开 `$env:TEMP\p4-runtime-status-trace\manifest-trust.txt` 或在现有 Ghidra 项目中跳到上述地址，继续比对清单请求交给 HTTP 客户端的证书配置与授权决策。

## 最新模块交接

### 0.47.1 安全审计与 Listen-Only 自动探测加固

- **全面核查结果**：
  - 路由核查：`route-inventory.tsv` 64 条路径已覆盖 63 条（仅余 `/coredump.bin` 原始二进制下载，已有 `/coredump/info` 摘要接口）。
  - 引脚表核查：`CAN_PIN_LAYOUTS` 与 `.rodata` `0x48296b30` 完全一致；`stored_layout` (`0=A, 1=B, 2=Auto, 3=C`) 与 `active_layout` (`0=A, 1=B, 2=C`) 映射与 `0x48046bd2` 一致。
  - **关键安全修复（`can_bus.c`）**：由于 Layout A (`TX=2, RX=3`) 与 Layout B (`TX=3, RX=2`) 在 `TWAI0` 上 TX/RX 互换，新增 `probe_auto_layout()`：在 `Auto` 默认模式下先以 **Listen-Only** 逐一探测 Layout A/B/C（各 250 ms），仅当收到有效 CAN 帧时才切换 `normal`；未检测到总线流量时回退 Layout A 并保持 **Listen-Only**（不发 ACK、不驱动 TX、`can_bus_transmit` 返回 `ESP_ERR_NOT_SUPPORTED`）。
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.47.1 归档](artifacts/0.47.1/SHA256SUMS.txt)（应用 `0x11af00` 字节，合并镜像 `0x12af00` 字节）。

### 0.47.0 特斯拉 CAN 核心帧解码器

- **Ghidra 核心反编译结论（`0x4815d8ba` `can_rt`、`0x4ff25412` `fsd_p1`、`0x4815910c` 帧解码器）**：
  - 确认 3 路总线分工：`TWAI0`（底盘/车辆总线：`0x118` 档位、`0x399` DAS 状态、`0x3F5` 灯光）、`TWAI1`（Party/ADAS 总线：`0x31A`、`0x3FD`、`0x273`、`0x3C2`）、`TWAI2`（扩展总线：`0x3FD`、`0x286`）。
  - 还原 `0x118` (`DI_systemStatus`) 档位解码规则（`byte[2] >> 5` 限幅 `0..5`，对应 P/R/N/D）。
- **多路 RX Tap 与实时解码（`can_bus.c`、`tesla_can.c`、`tesla_can.h`、`main.c`）**：
  - 将 `can_bus.c` 的 RX Tap 升级为最多 4 路并发订阅（`can_recorder` 与 `tesla_can` 同时工作）。
  - 新增 `tesla_can.c` 实时解析上述核心 CAN ID 并暴露 `GET /api/can/telemetry`。
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.47.0 归档](artifacts/0.47.0/SHA256SUMS.txt)（应用 `0x11ad30` 字节，合并镜像 `0x12ad30` 字节）。

### 0.46.0 双核 `can_rt` 实时发送队列、CAN 实验工具与在线探测

- **双核 `can_rt` 实时发送（`can_bus.c`、`can_bus.h`）**：
  - 在 Core 1 创建高优先级 `can_rt` 任务与 32 帧发送队列 `rt_tx_queue`，提供 `can_bus_transmit(bus, id, ide, data, dlc, timeout_ms)` 封装 `twai_node_transmit`，与 Core 0 的网络/Web/`can_bg` 隔离。
- **CAN 实验与在线探测（`can_experiment.c`、`can_experiment.h`、`main.c`）**：
  - 在 NVS `p4_exp/presets_v1` 持久化最多 8 组实验帧预设，实现 `GET /api/can-experiment/status`、`GET/POST/DELETE /api/can-experiment/presets`、`POST /api/can-experiment/listen`、`/listen/stop`、`/source/confirm`、`/validate`、`/start`、`/stop`。
  - 补全 `GET /online/connectivity_check.txt` 与 `GET /online/status.html`（`max_uri_handlers` 扩至 96）。
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.46.0 归档](artifacts/0.46.0/SHA256SUMS.txt)（应用 `0x11a6d0` 字节，合并镜像 `0x12a6d0` 字节）。

### 0.45.0 车身/座舱外设、驾驶员配置与网关模块

- **座舱与网关模块（`vehicle_cabin.c`、`vehicle_cabin.h`、`main.c`）**：
  - 对照 Ghidra 反编译结果（`0x4814157a`、`0x4813e494`、`0x4814aec8`、`0x4813d894`、`0x4813c380`、`0x4813ce32`、`0x481672f6`、`0x4809c90e`、`0x4814e8a0`、`0x4813b5ba`），在 NVS `p4_cabin/cfg_v1` 与 `p4_vin/broadcast1` 持久化座舱外设与网关配置。
  - 注册并实现 12 个接口（`max_uri_handlers` 扩至 80）：
    - `GET/POST /ambient_config`、`GET/POST /api/seat/scenes`、`POST /seat_action`
    - `GET/POST /api/voice/config`、`GET/POST /config/ble_obstacle`、`GET/POST /config/uss_radar`
    - `GET /driver_profiles`、`GET/POST /api/vin-broadcast`
    - `GET /gateway/status`、`GET/POST /gateway/config`
    - `GET /config`、`POST /save`
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.45.0 归档](artifacts/0.45.0/SHA256SUMS.txt)（应用 `0x119150` 字节，合并镜像 `0x129150` 字节）。

### 0.44.0 车辆控制与辅助功能配置

- **车辆功能模块（`vehicle_features.c`、`vehicle_features.h`、`main.c`）**：
  - 对照 Ghidra 反编译结果（`0x4816812e`、`0x4816c4a2`、`0x480d7174`、`0x4813a79c`、`0x48148bcc`、`0x48148364`、`0x4813f878`、`0x4814b73a`、`0x480879a0`、`0x4816bc54`、`0x4816b536`），在 NVS `p4_features/cfg_v1` 持久化车辆功能配置与修订号校验。
  - 注册并实现 11 个接口（`max_uri_handlers` 扩至 64）：
    - `GET/POST /api/assist-mode/config`、`GET/POST /api/v14-activation-mode/config`
    - `GET/POST /fsd_activation/config`、`POST /fsd_auto_start/master`
    - `GET /speed_target/config`、`POST /speed_target/save`
    - `GET/POST /rear_fog/config`、`POST /rear_fog/runtime`
    - `GET /torque_nag/status`
    - `GET /ap_features/config`、`POST /ap_features/save`
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.44.0 归档](artifacts/0.44.0/SHA256SUMS.txt)（应用 `0x116de0` 字节，合并镜像 `0x126de0` 字节）。

### 0.43.0 PSRAM CAN 帧录制器与车辆协议配置

- **PSRAM CAN 帧录制器（`can_recorder.c`、`can_recorder.h`、`can_bus.c`）**：
  - 在 `can_bus.c` 中新增 ISR RX Tap 回调 `can_bus_register_rx_tap()`。
  - `can_recorder.c` 在 PSRAM 分配 `16,384` 帧环形缓冲区（384 KB），支持总线掩码与定时自动停止，实现 `GET /rec_status`、`POST /rec_start`、`POST /rec_stop`、`POST /rec_clear` 以及分块流式 CSV 导出 `GET /rec_download`。
- **车辆协议配置（`vehicle_protocol.c`、`vehicle_protocol.h`）**：
  - 对照 `0x48149ea8` 与 `.rodata` 参数表 `0x48258d88`，在 NVS `p4_proto/config_v1` 持久化 `revision`、`automatic`、`hardware`、`fsd`、`activation`、`gear`、`turn`、`lighting`、`activationCount`、`architecture`，实现 `GET/POST /api/vehicle-protocol/config`。
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.43.0 归档](artifacts/0.43.0/SHA256SUMS.txt)（应用 `0x115200` 字节，合并镜像 `0x125200` 字节）。

### 0.42.0 CAN / TWAI 核心驱动与诊断接口

- **TWAI 多控制器驱动（`can_bus.c`、`can_bus.h`、`main/CMakeLists.txt`、`main.c`）**：
  - 使用 ESP-IDF 6.1.1 `esp_twai_onchip.h` (`twai_new_node_onchip`) 安装并启动 3 路 500 kbps CAN 控制器（`TWAI0`、`TWAI1`、`TWAI2`），精确复用原版 `.rodata`（`0x48296b30`）提取的 Layout A/B/C 引脚表，并通过 NVS `p4_can/layout` 持久化。
  - 注册 ISR 回调统计各总线 `rxCount`、`txDoneCount`、`txFailedCount`、`busErrorCount`、`arbLostCount`、`busOffCount`、`recoveryCount` 与 1 秒滑动窗口热 ID（`HOT_ID_CAPACITY = 64`），`can_bg` 任务负责自动 Bus-Off 恢复与窗口快照滚动。
  - 实现 `can_bus_quiesce()` / `can_bus_restore()` 供布局切换、OTA 与恢复出厂调用。
- **新增 HTTP 路由（`main.c`）**：
  - `GET/POST /can_pin_layout`、`GET /can_diag`、`GET /can_hot_ids`、`GET /status`、`GET /runtime_status`（`max_uri_handlers` 扩至 48）。
- **构建与归档**：已通过 `build-p4.ps1` 编译并校验 [0.42.0 归档](artifacts/0.42.0/SHA256SUMS.txt)（应用 `0x113bf0` 字节，合并镜像 `0x123bf0` 字节）。

### 0.41.0 在线 OTA 收尾、完整恢复出厂与 CAN 核心逆向起步

- **在线 OTA 收尾（`firmware_online_status.c`、`Kconfig.projbuild`、`main.c`）**：
  - 对照原版 `0x48094378`、`0x480990de`、`0x48037564`、`0x480b626c`、`0x480b6f4a`、`0x480e9a66`，新增 `CONFIG_P4_ONLINE_OTA_ORIGIN`、`CONFIG_P4_ONLINE_OTA_TOKEN`、`CONFIG_P4_HARDWARE_PROFILE`、`CONFIG_P4_HARDWARE_REVISION`。
  - 实现 `POST /ota/online/check`、`POST /ota/online/madrid` 与 `POST /ota/online/install`，支持 HTTPS（`esp_crt_bundle_attach`）、清单字段与 `image_url` 校验、后台流式下载写入备用 OTA 分区、`psa/crypto.h` SHA-256 校验、设置下次启动分区并调度重启。未配置 `CONFIG_P4_ONLINE_OTA_ORIGIN` 时保持返回 `p4_manifest_unavailable` / `madrid_not_configured`。
- **完整恢复出厂（`management_factory_reset.c`）**：
  - 对照 `0x48175340`，启动执行 `RESET_PENDING` 时除清除 `p4_onboard` 外，同步擦除 `p4_mgmt` 命名空间（Wi-Fi 凭证、AP 密码、自动关闭与 OTA 开关），并将 `/factory-reset/status` 的 `scope` 更新为 `device_settings`。
- **构建脚本兼容（`tools/build-p4.ps1`）**：
  - 修正 Windows PowerShell 5.1 下内联 Python 引号剥离问题（改为标准输入传入校验脚本），并已生成通过校验的 [0.41.0 归档](artifacts/0.41.0/SHA256SUMS.txt)。
- **CAN / TWAI 核心初步反编译**：
  - 已反编译 `/can_pin_layout`（`0x48145b12`）、`/can_diag`（`0x4809f768`）、`/can_hot_ids`（`0x480ee4a6`）、`/runtime_status`（`0x48153a46`）、`/status`（`0x480ee2a4`）、`/api/vehicle-protocol/config`（`0x48149ea8`）及 `0x48046bd2` / `0x4814354e` / `0x48144be8`。
  - 从 `.rodata`（`0x48296b30`）还原出 3 路 TWAI（TWAI0/1/2）在 Layout A/B/C 下的全部 TX/RX GPIO 引脚映射。

### Wi-Fi 配网存储状态

原版 `0x4804cb52` 返回 `configurationState` 和 `configurationGeneration`，`0x4808a1b4` 在 `B40NET/recordV1` 写入成功后更新两项。只读追踪位于 `$env:TEMP\p4-wifi-config-0400\trace.txt`。0.40.0 在 `wifi_provisioning.c` 报告配网存储状态，启动时尝试迁移重建版早期两种配置格式。沿用当前 `p4_mgmt/sta_credentials` 布局，写入代数按本次启动统计。迁移失败且仍保留旧格式时继续使用旧配置，网页区分读失败和记录无效。

本机 C 模拟验证空记录、部分缺失、损坏、写入失败、迁移幂等、两种旧格式、断开及忘记。Chromium 验证存储状态显示和原 Wi-Fi 操作。测试日志位于 `$env:TEMP\p4-wifi-config-0400`，真实 NVS 及断电恢复待在板上验证。

[0.40.0 归档](artifacts/0.40.0/SHA256SUMS.txt) 已通过镜像、分区表和内嵌网页验证，未接板或刷写。源码已更新到 `codex/esp32-p4-rebuild`，重新抓取后确认完整 Git tree 一致。

### 上联 Wi-Fi 无线诊断

原版路由回调 `0x48084f4e`、状态构造函数 `0x4804cb52` 和网页的 `loadWifiStatus` 分别见 `analysis-P2.3.0.3/wifi-status-decompile.txt` 和 `embedded-web.html.txt`。0.39.0 用 `station_uplink.c` 的事件状态和 `management_network.c` 的 C5 查询恢复实时关联 SSID、BSSID、信道、频段、RSSI、样本年龄及本次启动的尝试和断开计数。连接代数变化、两秒到期及暂时不可读的情况会让旧样本失效。网页将实际关联 SSID、信道和信号强度显示在外部网络一栏。

本机 C 模拟覆盖缓存到期、关联中途变化、扫描及切换抑制、字段缺失、SSID 转义、计数与配置应用的原有行为。Chromium 验证扫描、配网、断开及新字段的显示。日志和测试在 `$env:TEMP\p4-wifi-radio-0390`。[0.39.0 归档](artifacts/0.39.0/SHA256SUMS.txt) 已通过镜像、分区表和网页校验。板上还需对照真实 C5 的 2.4 GHz 和 5 GHz 上联读取，并检查切换状态。本轮未接板或刷写。

源码已同步到 `codex/esp32-p4-rebuild`。从 GitHub 重新抓取后确认提交及完整 Git tree 与待发布源码一致。

### 诊断报告的浏览器指标

原版网页在 `fetchStatusJson` 记录等待响应头、读取正文和解析的分段耗时，在 `snapshotWebClientMetrics` 保留最近 48 条，最后由 `captureWebTransportEvidence` 将其与设备 `/web_metrics` 放入同一报告。重建版 `main/dashboard.html` 给现有诊断 JSON 增加 `clientWebMetrics`，保留原来的 `sections` 和启动会话一致性判断。新增指标记录路径、计时和字节数，省略查询参数、POST 和响应内容。板端套接字统计继续由 `/web_metrics` 提供。

Chromium 本地模拟通过 48 条历史覆盖、UTF-8 和分块字节数、JSON 解析错误、HTTP 错误、超时、POST 排除及原报告导出流程。构建日志和浏览器脚本位于 `$env:TEMP\p4-browser-metrics-0380`。[0.38.0 归档](artifacts/0.38.0/SHA256SUMS.txt) 已通过镜像、分区表及内嵌网页校验。本轮未接板或刷写。

源码提交 `0a1620f1528234f17c755e114d7e027cc98d00f2` 已更新至 `codex/esp32-p4-rebuild`。重新抓取后确认远端完整 Git tree 与本地待发布源码一致。

### 0.37.0 源码交付

在 `Ronnie2026/esp32-c5-fsd` 建立了 `codex/esp32-p4-rebuild` 分支，保留 `main` 上已有的 Ghidra 跟踪脚本。提交中的 `firmware-rebuild` 有 61 个文件，包含 C/HTML 源码、ESP-IDF 配置、依赖锁、分区 CSV 和构建工具。已从 GitHub 重新抓取分支，比较完整 Git tree 与本地待发布文件，内容一致。

`build-p4.ps1` 直接核对已验证分区表的 SHA-256，因此只含源码的工作目录也能运行归档校验。使用待发布文件和本机现有 Ninja 缓存重跑成功，生成的应用、合并镜像和分区表与本地 0.37.0 归档哈希完全一致。两个原始 BIN 仍位于根目录 `reference-firmware`，重建镜像位于本地 `artifacts/0.37.0`。重建工程的 `.gitignore` 排除了生成物和本机配置。

### 跨启动的主机链路故障记录

原版 `0x4817f974` 将当前和上一故障复制到诊断响应。沿记录引用找到 `0x4ff2f038`，首次写入 RTC `0x501091e0` 对应的结构后更新待处理标记，后续故障合并计数。`0x4817f706` 启动时核对标记、版本、校验和及 ELF 哈希格式，取出记录后清除 RTC 标记。只读 Ghidra 跟踪见 `$env:TEMP\p4-hosted-retention-0370\history.txt`。

重建版在 `hosted_diagnostics.c` 保留每次启动收到的首个 ESP-Hosted 传输故障，用 CRC 和写入标记识别完整记录，暖重启后读入 `memory.networkFault.hostedTransport.previous`，冷启动丢弃剩余记录。`board_diagnostics.c` 同时返回原启动会话 ID 和原 ELF 哈希，网页显示上一启动内的首次故障时刻。原版特定的 SDIO 缓冲区原因和长度仍待恢复。

C 模拟通过重复故障、暖重启、冷启动、损坏校验、读取后清除、会话标识、零及 64 位时间和分块 JSON 验证。Chromium 验证上一启动记录和旧响应兼容。构建日志和测试位于 `$env:TEMP\p4-hosted-retention-0370`。[0.37.0 归档](artifacts/0.37.0/SHA256SUMS.txt) 已通过镜像和分区校验，链接结果确认 `retained_fault` 占 104 字节且位于 `.rtc_noinit`。本轮未接板或刷写，真实暖重启保留待验证。

### 主机链路与网页耗时诊断

原版 `/system_status` 回调 `0x480a319e` 将网络故障放在 `memory.networkFault`，将网页耗时放在 `loops.web`，证据在 `analysis-P2.3.0.3/version-decompile-rv32.txt`。0.36.0 在 `hosted_diagnostics.c` 记录 ESP-Hosted 链路事件，`board_diagnostics.c` 输出 `memory.networkFault.hostedTransport`、`loops.web` 和快照时间，`dashboard.html` 显示 P4–C5 链路、故障次数及网页耗时。计数和时间以本次启动为范围，原版缓冲区故障计数与跨启动故障持久化仍待恢复。

C 模拟验证注册失败、初始未知、建立、断开、重复故障、故障后恢复、64 位时间及普通和分块 JSON。Chromium 验证故障和恢复、字段缺失及数值为零时的显示。构建日志、测试和模拟 JSON 位于 `$env:TEMP\p4-hosted-diagnostics-0360`。[0.36.0 归档](artifacts/0.36.0/SHA256SUMS.txt) 已通过镜像、分区表及内嵌网页校验。本轮未接板或刷写。板上可对照实际链路事件核实故障计数及恢复，一并观察外部 Wi-Fi 状态。

### 网页性能诊断

原版 `/web_metrics` 回调 `0x48088658` 输出正文长度、套接字写入字节数、写调用次数、零写入、短写、完成和超时状态。Ghidra 证据在 `$env:TEMP\p4-runtime-status-trace\web.txt` 的该回调内。重建版由 `main.c` 的 HTTP 会话初始化安装发送回调，`web_diagnostics.c` 保存 24 条历史，`board_diagnostics.c` 和 `board_tasks.c` 将任务快照的分块响应接入统计。指标由诊断报告现有的 `/web_metrics` 查询带出。

C 模拟覆盖普通和分块发送、短写、零写入、超时、耗时校对和滚动保留最近 24 条。构建、用例及模拟 JSON 位于 `$env:TEMP\p4-web-write-metrics-0350`。0.35.0 已通过镜像校验、分区表对照及内嵌网页校验。[0.35.0 归档](artifacts/0.35.0/SHA256SUMS.txt) 保留完整哈希。板端验证应从任务快照请求后读取 `/web_metrics` 开始，并核查正常连接和中途断开各自的记录。本轮未接板或刷写。

### 崩溃转储摘要

原版 `GET /coredump/info` 的回调 `0x480d39f0` 分别输出镜像校验和摘要结果，可在 `$env:TEMP\p4-coredump-trace\trace.txt` 搜索 `summaryAvailable`、`summaryResult`、`crashedTask`、`crashedAppElfSha256Prefix`。重建版在 `main/board_coredump.c` 使用 ESP-IDF 摘要接口，响应只包含用于识别崩溃固件的 ELF 哈希前缀和经过 JSON 转义的任务名。`main/dashboard.html` 分别展示镜像和摘要状态。`panicReason` 的原版来源仍待核实。

本机 11 项 C 模拟通过，覆盖转储不存在、偏移或大小异常、校验或读取失败、摘要为空、哈希前缀非法、摘要读取失败和有效摘要。Chromium 验证按需查询、有效与不可用摘要及旧状态。构建日志与模拟脚本位于 `$env:TEMP\p4-crash-summary-0340`。真实板卡写入的转储仍待验证。

0.34.0 已通过 ESP32-P4 构建、镜像校验、分区表对照及网页逐字节核对。镜像与校验记录见 [0.34.0 归档](artifacts/0.34.0/SHA256SUMS.txt)。未接板或刷写。

### 管理热点自动关闭

证据链从原版 `embedded-web.html.txt` 的 `setWifiApAutoOff` 到路由回调 `0x4813a3d6`，再从期限变量 `0x4ff602e4` 追到 `0x48179a78`。原版设置 300 秒空闲窗口，检测上联与热点客户端，操作失败后延迟 5 秒重试。Ghidra 输出 `trace.txt` 和 `timer.txt` 在 `$env:TEMP\p4-ap-auto-off-4f2cd4f1ee6449fbb4af4eb4ae3d9ef4`，项目以只读方式打开。

0.33.0 在 `main.c` 注册 `POST /wifi/ap-auto-off`，`management_network.c` 处理同源设置、NVS `p4_mgmt/ap_auto_off`、空闲计时和模式切换，`dashboard.html` 提供开关和倒计时。旧配置默认关闭。网页仅通过管理热点访问，自动关闭期间上联接口不提供管理入口。上联丢失后的 P4/C5 射频切换和 DHCP 恢复须用板卡验证。

本机 C 模拟验证了设置提交、非法输入、写入失败、倒计时、客户端加入、上联变化及切换失败重试。Chromium 使用本地模拟接口验证了请求字段、保存失败后还原开关、开启、关闭和倒计时显示。上述临时目录包含 C 和浏览器用例与日志。打包脚本在复制内容已变的输入后更新时间戳，避免 Ninja 继续复用时间较新的旧产物。启动配置已为 26 条 HTTP 注册预留 26 个位置。

最终编译与打包通过，产物和完整哈希在 [0.33.0 归档](artifacts/0.33.0/SHA256SUMS.txt)，分区表与 0.32.0 一致。已验证最新源码的应用和合并镜像。未连接板卡、刷写设备或推送 GitHub。

### ESP32-P4 离线空目录构建

本轮使用本机 ESP-IDF 6.1.1、原生 Ninja 和已缓存的 ESP-Hosted 3.0.10。在 `$env:TEMP\p4-offline-clean-d2292d7fb77849078546037ce6872e5c` 内复制工程输入和本地组件，从空目录生成 `sdkconfig` 并编译。工作区源码和 `artifacts/0.32.0` 归档未改动。

离线配置需设置 `IDF_COMPONENT_MANAGER=0` 和 `PIP_NO_INDEX=1`，并通过 `EXTRA_COMPONENT_DIRS` 指向隔离目录内的 ESP-Hosted 组件。关闭组件管理器后，应用初次编译因找不到 `esp_hosted.h` 停止。隔离目录中的 `offline-component-link.cmake` 通过 `CMAKE_PROJECT_p4_status_rebuild_INCLUDE` 加载，在 CMake 完成目标创建后把应用目标链接到本地 ESP-Hosted 组件。重新配置已通过，构建日志位于 `build.log`，配置日志位于 `configure-with-local-link.log`。

复现时将 `CMakeLists.txt`、`sdkconfig.defaults`、`partitions.csv`、`dependencies.lock` 和 `main` 复制到隔离的 `src`。组件来自上一轮缓存中的 `managed_components\espressif__esp_hosted`，放在 `src\local_components` 下。配置使用 `-G Ninja`、`-DIDF_TARGET=esp32p4`、`-DCMAKE_MAKE_PROGRAM=<Ninja>`、`-DPYTHON=<ESP-IDF Python>`、`-DPYTHON_DEPS_CHECKED=1` 和上述两个组件参数。将本机 ESP-IDF、RISC-V 工具链、CMake 和 Ninja 加入构建环境，再运行 `ninja -C <隔离构建目录> -j 8`。本次验证还通过本地拒绝连接的代理禁用了依赖下载入口。

Ninja 完成 1,217 个步骤并正常退出。应用 `build\p4_status_rebuild.bin` 为 ESP32-P4、最低芯片版本 v3.1、固件 0.32.0。校验和、镜像内部哈希及应用分区容量检查均通过。已逐字节核对合并镜像中的四段及 `0xFF` 填充，应用内嵌的 `dashboard.html` 与源码一致。未连接设备或刷写，本轮只验证本地构建。

| 文件 | 本轮 SHA-256 | 对照 0.32.0 归档 |
| --- | --- | --- |
| 应用 `build\p4_status_rebuild.bin` | `ADBD5E32D6EADFF44F0790EC0A5FAFEBBEA39AE933360FCD75FC94D9880EB3B3` | 不同 |
| 合并 `firmware.factory.bin` | `C65B198A032B1EE24444EAB26B17EC4BFCBBE0A32CE4321096D1F21655ACD7C8` | 不同 |
| 分区表 `build\partition_table\partition-table.bin` | `6731888B421C3946DAC16356659877021E0F46DBD1C55ABAFA17989EB7265387` | 一致 |

隔离目录中的 `comparison.json` 包含两组完整哈希，`image-info.txt` 包含镜像检查明细。应用镜像记录的构建时间是 `13:47:10`，归档为 `09:36:08`。空目录生成的配置选择 `CONFIG_ESP_HOSTED_P4X_C5_DEV_BOARD_FUNC_BOARD`，归档使用的缓存选择 `CONFIG_ESP_HOSTED_P4_DEV_BOARD_NONE`。两者的 SDIO 槽位均为 1，CLK/CMD/D0–D3/复位引脚均为 18/19/14/15/16/17/54。本轮已经验证源码可离线构建。若后续需要验证逐字节可复现性，先统一构建时间输入及完整 `sdkconfig` 后再做哈希对照。

### 此前完成的模块

[build-p4.ps1](tools/build-p4.ps1) 已写入工程，并在本机经由 Ninja 重新编译、链接及归档。重编后的应用、合并镜像和分区表与已归档的 0.32.0 文件对应哈希一致。复用构建缓存时，脚本按文件内容同步和校验源码，既有归档目录会保留。

在线清单取证和离线核对已完成。[verify_ota_manifest.py](tools/verify_ota_manifest.py) 使用原始 OTA 样本及合成清单通过验证，另有 14 个拒绝用例通过。原版接收、字段校验和授权检查分别位于 0x480b626c、0x4809997e、0x480b60d8，详见 README。这一轮只新增本地工具，直接从已校验的 0.32.0 固件继续。

## 下一步

1. 按 [路由对照表](../analysis-P2.3.0.3/route-inventory.tsv) 继续成组恢复。一次 Ghidra 路由注册扫描记录到原版 63 个不同路径，当前有 24 个同名入口。管理重启、首次设置及本地清除流程已恢复。原版两个在线探测路径共用 `0x480d638a`，依赖 Host 和在线模式。原版恢复出厂会清除更多设备记录，重建版目前仅清除本地首次设置。本轮新增在线检查的前置判断及本地备用槽版本比较。源文件为 main/firmware_online_status.c、main/firmware_release.c 和 main/firmware_slots.c。原版状态、检查及比较函数分别在 0x480e9a66、0x48086a3c、0x48099566。清单请求模板已记在 README。下一批核对真实发布清单的来源真实性、签名格式和设备授权，再决定怎样接入在线检查与安装。路径计数不代表功能完成比例。
2. 首轮板上验收集中检查管理热点及其自动关闭与恢复、P4/C5、复位历史、崩溃转储状态、OTA 暂存及回退。Windows 当前列出 COM5 和 COM6，设备标识为 `VID_8087&PID_0ACA`，尚无可确认的 ESP32-P4 串口。未打开串口或刷写设备。

恢复额度后，可直接要求“读取 `firmware-rebuild/HANDOFF.md`，从最新版继续”。更新基线或切换模块时，同步更新本文和 README。
