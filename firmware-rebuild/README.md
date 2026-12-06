# ESP32-P4 固件重建

> [!WARNING]
> **当前版本 `v0.58.1` 默认处于纯只读 `Listen-Only` 关闭发帧状态（可在顶部安全条随时一键开启），已嵌入原版「T-2CAN FSD 设置」主界面（开发者模式免密 + 安全声明「记住我」），完成 CAN 核心与外围扩展模块的重构、144 项离线验证及浏览器 0 报错核验，实机台架对比验收前切勿直接用于实车控制。**
> 完整安全与反编译缺漏审计（原版 `P2.3.0.3` 与重建版对比）请见根目录 [../README.md](../README.md)。

## 当前状态与工程结构（v0.58.1）

- **最新归档基线**：`artifacts/0.58.1/`（基于 ESP-IDF `6.1.1`，目标 `ESP32-P4 rev 3.1` / `16 MiB Flash`，与 `../reference-firmware/` 中的参考分区表逐字节一致；跨机接续与阶段交接见 [HANDOFF.md](HANDOFF.md)）。
- **前端主界面与模块进展（`v0.53.0`–`v0.58.1`）**：
  - `v0.58.1` 为 `#legalNotice` 增加左下角「记住我」（`localStorage` 持久化不再重复弹窗），移除开发者模式密码校验以支持免密进入，并对齐 [pc_simulator.py](tools/pc_simulator.py) 全部接口结构（浏览器全流程复核 0 Console Error / 0 HTTP >= 400）。
  - `v0.58.0` 将原版 `embedded-web.html.txt`（`T-2CAN FSD 设置`）迁入 [dashboard.html](main/dashboard.html)（`992,271` 字节），在页面顶部整合 `#canTxSafetyBar`（`/api/can/tx-switch`），同步更新 [pc_simulator.py](tools/pc_simulator.py) 并在内置浏览器实测通过。
  - `v0.57.0` 新增 [spiffs_storage.c](main/spiffs_storage.c)（SPIFFS `/spiffs` + `B40NET/recordV1` + CRC32）、[firmware_manifest_verify.c](main/firmware_manifest_verify.c)（`mbedtls_pk_verify` 清单验签 + Madrid 状态）、[audio_prompt.c](main/audio_prompt.c)（`esp_driver_i2s` PCM 提示音）与 [ble_obstacle.c](main/ble_obstacle.c)（BLE 避障告警状态机）；完善 [management_cloud.c](main/management_cloud.c) 的 `/cloud/config`、`/cloud/settings/conflict` 与 `esp_http_client` HTTPS 上行，在 [dashboard.html](main/dashboard.html) 增加外围扩展面板，并新增 [test_peripherals_v057.py](tools/test_peripherals_v057.py)（`29/29` 断言通过）。
  - `v0.56.0` 新增 [can_helpers.c](main/can_helpers.c)（`FUN_ram_480fd3d8` `0x3EE`/`0x3E8`/`0x257`/`0x2F8`/`0x39B`/`0x045`、`FUN_ram_480fcd0a` `0x255`/`0x12B`、`FUN_ram_480fbd8a` `0x346` 三采样消抖），为 [can_gateway.c](main/can_gateway.c) 补全跨总线主动镜像转发队列 `can_gw_task`，在 [can_control_loop.c](main/can_control_loop.c) 展开 `0x273` 三路子状态机与 `100ms` 周期重发调度，并新增 [test_can_helpers_and_gw.py](tools/test_can_helpers_and_gw.py)（`33/33` 断言通过）。
  - `v0.55.0` 新增 [can_control_loop.c](main/can_control_loop.c)（对照 `FUN_ram_4811d176`、`FUN_ram_4807d7d4`）：实现 ISR 静态队列缓冲、急停/listen-only/总线在线/5000ms 冷却/Drive 挡位(`300ms`)/DAS `0x399` 校验和(`500ms`) 安全预检与 24-bit `seq24` 提交门控，并新增 [test_can_control_loop.py](tools/test_can_control_loop.py)（`41/41` 断言通过）。
  - `v0.54.0` 新增 [can_tx_encoder.c](main/can_tx_encoder.c) 对照 `FUN_ram_48074f78` 实现 `can_tx_rewrite_frame()` 与双锁提交 `can_tx_submit_rewritten()`（覆盖 Bus 0 `0x350`/`0x439`/`0x43A` 与 Bus 1 `0x3C2`/`0x102`/`0x36B`/`0x3A1` Rolling Counter + `0xC0` 校验和 + 无变更拦截），将 `management_auth_is_authenticated()` 全量串联至写接口，并新增 [test_can_parity.py](tools/test_can_parity.py)（`41/41` 断言通过）。
  - `v0.53.0` 导出第 3 批 Ghidra 反编译 `../analysis-P2.3.0.3/can-tx-core-decompile.txt`（10 个核心函数，2,240 行）。
- **运行时 CAN 发送开关（`v0.52.1`）**：`sdkconfig.defaults` 与 `Kconfig.projbuild` 默认将 `CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX` 设为关闭（`listen-only`），同时提供 [dashboard.html](main/dashboard.html) 网页一键开关与 `GET/POST /api/can/tx-switch`（NVS `p4_can/tx_enabled` 持久化），无需重编即可随时开启/关闭主动发帧（`normal` / `listen-only`）。
- **Ghidra 1:1 对齐（`v0.48.0`–`v0.51.0`）**：
  - 对照 `../analysis-P2.3.0.3/can-and-auth-decompile.txt`（`FUN_ram_4815910c`、`FUN_ram_4805803c`、`FUN_ram_4811f5c2`、`FUN_ram_48128e64`），在 `can_bus.c` 增加总线代际计数 `can_bus_generation()`；在 `tesla_can.c` 1:1 对齐 **`0x118`、`0x31A`、`0x273`、`0x3F5`、`0x399`、`0x3A1`、`0x389`、`0x2BA`、`0x293`、`0x286`** 的校验和、标志位与时效保护。
  - 补齐 `GET /coredump.bin` 与 Captive Portal 路由，对照 `handlers-batch2-decompile.txt` 新增 [management_auth.c](main/management_auth.c)（`/auth/*`、`/ota/authorize*`）与 [management_cloud.c](main/management_cloud.c)（`/management/status`、`/reboot/status`、`/fsd_records/*`、`/api/dnd/seat-alert`、`/cloud/*`），使 `route-inventory.tsv`（`64/64`）与原版 `.rodata`（`65/65`）路由覆盖均达 **100%**。
- **安全开关说明**：在 [Kconfig.projbuild](main/Kconfig.projbuild) 的 `CAN bus safety` 菜单下提供 `CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX`（默认 `n`），关闭时强制锁定 `TWAI listen-only` 模式并禁用 `can_bus_transmit()` 与 `/api/can-experiment/start`（返回 `403 can_tx_locked_listen_only`）。
- **PC 无硬件调试模拟器**：新增 [pc_simulator.py](tools/pc_simulator.py)，可在本机启动 `http://127.0.0.1:8080/`（加载 `main/dashboard.html`）与 `http://127.0.0.1:8080/sim`（CAN 帧注入控制台）。
- **核心目录**：
  - `main/`：共 `40` 个 C 源文件与头文件，累计注册 `114` 个方法+URI 句柄（`95` 条独立路径），涵盖管理/鉴权/云端状态/诊断/OTA/Wi-Fi、3 路 TWAI CAN 驱动（`can_bus.c` 含 `/api/can/tx-switch`）、24 槽网关与主动转发（`can_gateway.c`）、核心车控闭环（`can_control_loop.c`）、辅助处理器（`can_helpers.c`）、TX 帧重写器（`can_tx_encoder.c`）、PSRAM 录制器（`can_recorder.c`）、被动遥测解码（`tesla_can.c`）、CAN 实验接口（`can_experiment.c`）以及车控/座舱配置骨架（`vehicle_protocol.c`、`vehicle_features.c`、`vehicle_cabin.c`）。
  - `tools/`：[build-p4.ps1](tools/build-p4.ps1)、[test_can_parity.py](tools/test_can_parity.py)、[test_can_control_loop.py](tools/test_can_control_loop.py)、[test_can_helpers_and_gw.py](tools/test_can_helpers_and_gw.py)、[pc_simulator.py](tools/pc_simulator.py)、[verify_ota_manifest.py](tools/verify_ota_manifest.py)。
  - `../reference-firmware/`：原版 `LineFlash` 与 `OTA` 参考样本；`../analysis-P2.3.0.3/`：Ghidra 逆向工程库与反编译导出记录。
- **已知安全边界**：`vehicle_*` 与 `/cloud/*` 尚未实现原版 CAN 发送控制闭环、云端上行与 BLE/音频驱动；`can_bus.c` 默认处于 `listen-only` 纯只读模式并支持通过网页开关随时开启发帧，剩余底层 CAN TX 编码差异详查根目录审计表。

---

## 0.1.0–0.40.0 早期逆向与重建记录

本工程根据 P2.3.0.3 OTA 镜像的静态分析结果，用 C 和 ESP-IDF 重建已确认的功能。工程入口是 `main/main.c`，功能按模块放在 `main/`，构建版本由根目录的 `CMakeLists.txt` 管理。

首个重建接口是 `GET /status_fast` 的 `firmwareVersion` 和 `uptime`。原镜像路由回调位于 `0x480864ee`，状态构造函数位于 `0x480452c0`。响应中的 `P2.3.0.3` 是用于复现观察结果的样本值，`uptime` 是从开机计时器读取的整数秒数。

`GET /system_status` 提供芯片型号、芯片修订版、本次构建的 ELF SHA-256，以及普通堆、内部 RAM、DMA 和已注册 PSRAM 的堆统计。接口还报告本次启动的复位原因，以及片上温度的当前值和采样范围，单位为 0.1 °C。重建版在收到诊断请求时采样，极值从本次启动后的首次成功采样开始累积。传感器初始化或读取失败时，接口返回 `temperature.valid=false`，其他诊断信息仍可读取。

原镜像在 `0x480a6bae` 注册诊断路由，回调 `0x480a319e` 生成这些字段，网页的 `renderSystemStatus` 负责显示。复位原因的十种名称及未知值回退对应原镜像函数 `0x48032a2a`。原固件在诊断回调报告的板卡配置是 `p4c5-integrated-sn65hvd230-x3`。复位历史、各核心原始复位原因、原版定时采样周期及任务诊断仍待恢复。

在 ESP-IDF 6.1.1 环境中从本目录构建，目标是 ESP32-P4 rev 3.1 系列和 16 MiB Flash。启用 Wi-Fi Remote 后，本机的 PlatformIO/SCons 构建在 Windows GCC 响应文件阶段报参数错误，联网版本采用 ESP-IDF 的原生 Ninja 构建规则。

```powershell
idf.py set-target esp32p4
idf.py build
```

在已经配置本地 Ninja 缓存的 Windows 上，可从工程目录运行 [build-p4.ps1](tools/build-p4.ps1)。脚本同步源码并构建，校验目标、版本、C5 与回退配置、参考分区表，以及四个合并偏移。通过后在指定的新目录写入应用及合并镜像、镜像校验记录和 SHA-256 清单。

```powershell
.\tools\build-p4.ps1 -OutputDirectory .\artifacts\new-build
```

应用启动 HTTP 服务并注册只读状态路由。0.4.0 源码新增 P4 到 C5 的 Wi-Fi 主机链路，使用 ESP-Hosted 3.0.10 和 ESP-IDF 6.1.1 的 Wi-Fi Remote 接口。配置采用原镜像的 SDIO Slot 1、4 位总线、40 MHz 以及 CLK/CMD/D0–D3/复位 GPIO `18/19/14/15/16/17/54`。C5 需要已经运行兼容的 Hosted 协处理器固件，实际板卡联调尚未完成。

管理热点配置有效 WPA2 口令后使用 `100.100.1.1/24`。在本地 menuconfig 的 `Management access point` 中设置 SSID 和口令，或在设备 NVS 默认分区的 `p4_mgmt` 命名空间提供字符串 `ap_password`。默认口令为空，读取不到本地配置时不会启动热点。构建口令会进入生成的镜像，公开分发的构建应保留默认空值。源码不使用原设备的登录口令。

原镜像将 `GET /wifi/status` 注册到 `0x48084f4e`，重建接口报告 AP 启停、客户端数、SSID 和当前信道。0.6.0 支持通过设备 NVS 的 `p4_mgmt` 命名空间读取 `sta_ssid` 与 `sta_password`。两项有效且管理 AP 已配置时，启动 AP/STA 并尝试连接上游 WPA2 或兼容网络，接口在关联和取得 IPv4 地址后分别更新状态。STA 设置失败时回退到 AP 模式。HTTP 服务绑定到 AP 的 lwIP 接口，上游 STA 接口不提供管理入口。

0.7.0 加入连接失败及断线后的自动重连，公开 `retryInSec`、`failureStreak` 和最近断线时间。原镜像在 `0x4804cb52` 用重试截止时间与当前时间之差向上取整，生成 `retryInSec`。延迟序列采用重建版的 2、4、8、16、32、60 秒，成功取得 IPv4 地址后清零。模拟测试覆盖倒计时、队列暂满后的重试、退避上限、地址到达及清理。

0.8.0 重建 `POST /wifi/scan`，原镜像的注册回调位于 `0x48088f28`。扫描在后台任务中运行，`GET /wifi/status` 返回 `scanState` 及最多 12 条 `networks` 记录，每条包含原网页读取的 `ssid`、`rssi` 和 `secure`。AP/STA 模式可在尚未配置上游凭据时扫描，自动重连会等当前扫描完成再尝试。

0.9.0 重建 `POST /wifi/connect` 的保存流程。原镜像在 `0x4813bd2e` 注册回调，网页使用 URL 编码提交 `ssid` 和 `password`。新实现接受管理热点同源请求，将两项共同写入 `p4_mgmt/sta_credentials`，启动时也可读取先前的独立 NVS 键。

0.10.0 源码在 AP/STA 可用时会在保存后排队切换 STA，保持管理 AP 运行。处理会等待扫描完成；如果 STA 正在连接或已经关联，则先请求断开，再等待断开事件或两秒超时。状态接口提供 `applyPending` 和 `applyFailed`，实际关联和取得地址仍使用原有状态字段。如果无法排队，响应仍提示重启，保存的凭据将在下次启动时读取。

原镜像将 `GET /ota/status` 注册到 `0x480e4cae`。重建接口通过 ESP-IDF 查询运行、启动和下次升级分区、目标分区容量及待验证状态。0.6.0 源码增加实际应用 ELF 的 SHA-256，并通过 `bootValidationKnown` 区分未取得验证状态与已取得且不在待验证阶段。升级授权、写入与切换仍待恢复。

`partitions.csv` 来自 16 MiB LineFlash 的分区表。ESP-IDF 工具生成的 3072 字节与原镜像 `0x8000` 处逐字节一致，包括 NVS、OTA 元数据、两个应用槽、SPIFFS 和 coredump 分区。

在 LineFlash 中校验到两个标准 ESP32-P4 镜像，分别是 `0x2000` 的引导程序和 `0x10000` 的应用。扫描未识别出独立的标准 ESP32-C5 镜像，因此该素材未提供可直接验证的 C5 镜像。

原 ESP-Hosted 默认配置函数 `0x4800fc20` 调用 `0x480249ec`，后者从 `0x482581e8` 复制 72 字节配置。该结构以 `40000` 开头。应用初始化代码在 `0x48032540` 调用同一复制函数，随后从 `gp - 0x720` 读取七个字节并写入配置结构的 `0x0c` 至 `0x3c` 字段，再调用 `0x4800fd90` 提交结构。启动代码将 `gp` 设为 `0x4ff4bc80`，镜像加载段在 `0x4ff4b560` 的七个字节为 `18,19,14,15,16,17,54`，与默认结构中对应的 GPIO 值相同。此结论来自静态分析，P4 与 C5 的实际通信尚未验证。

已验证的 0.8.0 应用与合并镜像位于 `artifacts/0.8.0`。应用镜像通过 esptool 的 ESP32-P4 芯片、校验和与 SHA-256 验证，ELF 确认链接了 Wi-Fi Remote 扫描及两个扫描状态处理入口。合并镜像在 `0x8000` 包含与原版一致的分区表，并在 `0x10000` 包含同一份应用镜像。早期镜像保留在 `artifacts/0.1.0` 至 `artifacts/0.7.0`。镜像均未刷入设备。

0.9.0 的已校验应用与合并镜像位于 `artifacts/0.9.0`。ELF 包含配网保存与凭据加载函数，合并镜像继续使用原版分区表。配网表单解析通过本机测试，设备上的写入和启动读取仍待验证。

0.10.0 的已校验应用与合并镜像位于 `artifacts/0.10.0`。即时切换通过模拟测试，覆盖首次配置、扫描等待、旧连接断开、超时及配置失败。尚未上板验证即时切换。

0.11.0 恢复原版网页的 `POST /wifi/disconnect` 和 `POST /wifi/forget`，对应原镜像 `0x4813a0cc` 和 `0x4813ad36`。断开保留 SSID 和凭据并持久化停用状态，忘记则移除保存的上游配置与旧版 NVS 键；两种操作都会停止 STA 自动重连，并保持管理热点。状态接口只返回保存的 SSID。模拟测试覆盖旧版 NVS 格式、停用后取消重连及忘记后禁止回退到旧凭据。

0.12.0 恢复 `POST /wifi/ap-config`。原镜像的注册回调位于 `0x4813b970`，原网页以表单提交 `password`。重建版先确认同源请求并排队，回复后再应用密码。驱动成功后保存到 `p4_mgmt/ap_password` 并请求现有客户端重新认证。若保存失败，尝试恢复先前的 AP 配置。状态接口返回 `apRestartPending` 及回退结果。启动时已保存的密码优先，构建配置作为回退；提交空值仅在配置了有效构建口令时恢复该值。

0.13.0 恢复只读 `GET /ota/slot`，原固件将该路由注册到 `0x48146524`。重建版检查非运行槽，区分空槽、无效镜像和读取失败。通过 ESP-IDF 镜像校验后才返回应用版本与 SHA-256。参考 LineFlash 中的备用 `app1` 分区从 `0x610000` 起，完整 6 MiB 均为空。Madrid 预装元数据和分区切换仍待恢复。

0.14.0 恢复本地 `POST /ota/start`、`POST /ota/upload` 和上传前的 `POST /ota/cancel`。使用原网页的授权头、文件长度、整文件 SHA-256 和原始二进制请求体。管理热点绑定和同源检查适用于写请求，并需在 NVS `p4_mgmt` 中显式设置 U8 键 `ota_enabled=1` 才签发上传令牌。上传只写备用槽，且仅在运行分区和下次启动分区一致时接受。上传中断或校验失败时尝试使已写镜像头失效。成功返回 `staged:true`，启动分区及当前运行镜像均未切换。原网页的上传成功文案会提示自动重启，重建版的切换与重启仍待恢复。

0.15.0 新增显式 `POST /ota/slot`。使用与原网页相同的 `address`、`sha256` 和 OTA 令牌，重新验证备用槽内容，拒绝陈旧确认以及运行镜像尚待验证时的切换。成功设置下次启动槽后安排延迟重启；无法安排重启时返回 `restartRequired:true`。上传依然只暂存，需另行请求切换。原版的 Madrid 标志及启动健康确认策略仍待恢复。

0.16.0 为重建版启用 ESP-IDF 引导程序的 OTA 回退。仅当运行镜像处于 `PENDING_VERIFY` 时，应用才在网络初始化前启动 45 秒计时。管理热点启动且全部路由注册后，健康任务每秒检查一次热点接口和 HTTP 服务任务，连续五次通过后确认镜像。超时向 ESP-IDF 请求回退，回退需要存在可启动的备用镜像。首次验证依赖支持回退的引导程序和 OTA 元数据，单独更新应用不会改变引导程序。原镜像的健康确认日志位于 `0x482354a0`，引用指令 `0x48179a14` 属于函数 `0x48176d56`。日志显示其健康判定涉及 CAN 和任务状态，这些判据尚未恢复。实际首启确认、断电和回退路径仍待上板验证。

0.16.0 的应用镜像、合并镜像、分区表和校验记录位于 `artifacts/0.16.0`。使用 ESP-IDF 6.1.1 原生 Ninja 完成编译。引导程序与应用配置均启用回退，分区表与参考 LineFlash 一致。本机模拟检查覆盖普通启动、任务创建失败、确认、采样中断、管理服务未启动、热点启动过晚和 HTTP 任务无响应。

### 管理页的固件版本

0.17.0 在管理热点的 `GET /` 提供离线管理页。浏览器读取 `/status_fast` 的 `firmwareVersion` 和 `uptime`。页面每五秒刷新，读取失败时保留上次成功的结果并重试。兼容版本沿用原版接口的 `P2.3.0.3`，重建镜像的实际构建版本可在 `GET /ota/status` 的 `buildVersion` 中查看。

原网页从 `pollFast` 发出请求，`updateStats` 把结果交给 `applyInternalVersion`，后者更新 `internalVersionText` 和 `otaInternalVersionTag`。Ghidra 中可从字符串 `/status_fast`（`0x4822c2c8`）查看交叉引用，找到将其与 `0x480864ee` 绑定的路由注册，再在 `0x48086546` 跟随调用进入状态构造函数 `0x480452c0`。重建版由 `dashboard.html` 中的 `pollStatus` 请求接口，`main.c` 中的 `status_fast_handler` 调用 `system_status.c` 中的 `system_status_json`，网页将响应交给 `renderStatus`。

0.17.0 的应用镜像及合并镜像位于 `artifacts/0.17.0`。校验确认应用镜像包含与源码一致的 HTML。本机 Chromium 用模拟接口验证了桌面及窄屏下的正常显示、断线重试、恢复和无效响应处理。设备端网页访问尚未上板验证。

### 管理页的系统诊断

0.18.0 对照原网页的 `loadSystemStatus` → `renderSystemStatus`，在同一个管理页上接入 `GET /system_status`。重建页面独立于版本状态，每十秒刷新芯片与修订版、ELF SHA-256、上次复位原因、片上温度，以及普通堆、内部 RAM、内部 DMA、PSRAM 的内存统计。温度字段以 0.1 °C 为单位，页面还原为 °C。DMA 总量和未检测到的 PSRAM 显示为缺失值。接口读取失败时保留最后一次成功的诊断数据并提示重试。原版 CPU 占用、任务列表和复位历史仍待恢复。

0.18.0 镜像位于 `artifacts/0.18.0`。应用镜像包含与源码逐字节一致的网页，合并镜像保留参考分区表。本机 Chromium 验证了桌面和窄屏上的诊断显示、异常响应、断线恢复、旧数据保留，以及温度和 PSRAM 不可用时的显示。实际板卡上的诊断数值尚未验证。

Ghidra 交叉引用显示，`core0Tenths`、`core1Tenths` 的引用指令分别位于 `0x480a548e`、`0x480a54a0`，均归属诊断回调 `0x480a319e`。该回调也引用 `taskCount`，另一处引用位于函数 `0x4804b43a`，可用来追踪任务统计的来源。

### CPU 与任务计数

0.19.0 根据 `0x480a319e` 的反编译结果，将 `taskCount` 放在 `cpu` 对象内。CPU 采样有效时才返回 `core0Tenths` 和 `core1Tenths`。接口同时报告活动核数、采样窗口和 CPU 频率。任务数由 FreeRTOS 提供，包含空闲任务和本工程新增的诊断任务。

重建版为每个活动核启动一个低优先级采样任务，约每秒读取一次同核空闲任务的累计运行时间，按时间差计算忙碌比例。时间基准为 ESP Timer，计数器为 64 位。多核的窗口略有差异时，`sampleWindowMs` 返回较长的窗口。采样未就绪或过期时，页面显示对应状态。原固件的调度实现和 `?tasks=1` 任务明细仍待恢复。

0.19.0 镜像位于 `artifacts/0.19.0`。本机核对了单核和双核采样、诊断响应的字段格式，以及网页的 CPU 状态显示。应用镜像和合并镜像已通过校验，板上测量尚未验证。

### FreeRTOS 任务明细

0.20.0 恢复原诊断回调 `0x480a319e` 的 `GET /system_status?tasks=1`。响应在常规诊断字段后附上 `tasksTruncated`、`taskScanUs` 和 `tasks`。每个任务包含名称、编号、核绑定、状态、当前及基础优先级、最小栈余量和累计运行时间。普通首页轮询继续使用不带参数的接口，展开任务明细时才请求快照。

重建版通过 FreeRTOS 创建和删除钩子维护固定大小的任务名称表。内核快照生成后可能有任务退出，序列化时只通过任务编号取名称副本。已退出或未登记的任务名称为空。未绑定任务的核值为 `-1`。当前实现最多采集 48 个任务；超过容量、分配失败或采样期间任务数增长导致内核拒绝快照时，返回空列表并标记快照不完整。

0.20.0 镜像位于 `artifacts/0.20.0`。编译后确认 FreeRTOS 内核对象引用了两个名称钩子。宿主测试覆盖任务退出、任务数变化、容量超限和 JSON 字段。Chromium 用模拟接口验证了桌面及窄屏的展开显示、错误提示、快照不完整提示和折叠状态下的请求行为。快照耗时及板端行为尚未实测。

### 复位原因与启动历史

原版诊断回调重用 `0x48032ad4` 将两个核的 ROM 复位码转成文本。原版历史输出函数 `0x4809f634` 使用 `rtc_noinit_four_session`，同时输出 `previousBoot` 和容量为 3 的 `rebootHistory.sessions`。单条记录由 `0x4809ec12` 构造，分别报告本次会话的启动原因和下次启动读到的终止原因。

0.21.0 在 `/system_status` 恢复两个核的 ROM 原始复位码、启动会话编号和最近三次启动历史。重建版在 RTC 保留内存存放两个带 CRC 的检查点，每五秒刷新当前会话的估算运行时间。最近副本损坏时读取前一个有效副本，冷启动会开启新的记录窗口。网页把历史运行时间标为下限。原版记录中的运行阶段标记及协议相关字段尚未恢复。

0.21.0 镜像位于 `artifacts/0.21.0`。ELF 确认检查点放在 `.rtc_noinit` 的 `NOBITS` 区域。宿主测试覆盖软件复位、CRC 损坏回退、历史容量、冷启动和两个副本均无效。Chromium 用模拟接口验证了历史显示和空记录状态。实体板卡的 RTC 保留行为尚未验证。

### Wi-Fi 配网页面

0.22.0 将扫描、保存并连接、断开和忘记网络接入管理页。页面从 `GET /wifi/status` 读取热点、外部网络、重试和扫描状态，通过 `POST /wifi/scan`、`/wifi/connect`、`/wifi/disconnect` 和 `/wifi/forget` 提交操作。连接表单按 UTF-8 字节校验 SSID，并沿用后端对 WPA2 密码的限制。设备确认保存凭据后，页面清空密码输入框。合并镜像和应用镜像位于 `artifacts/0.22.0`。Chromium 已用模拟接口验证整个配网流程，尚未上板联调。

0.23.0 对照原网页的 `saveWifiAp`，将管理热点改密接入 `POST /wifi/ap-config`。初始响应只确认已排队，页面在 `/wifi/status` 报告更新结束后才显示成功或回退结果。改密导致连接断开时，重新加入热点即可继续查看状态。只有构建时配置了有效的默认密码，页面才提供恢复入口。Chromium 用模拟接口验证了密码格式、请求编码、等待、成功、恢复默认及两类回退结果。

0.33.0 恢复管理热点自动关闭。原网页的 `setWifiApAutoOff` 向 `/wifi/ap-auto-off` 提交 `enabled=1` 或 `enabled=0`。路由回调 `0x4813a3d6` 写入开关并设置 300,000 毫秒期限。跟随期限变量 `0x4ff602e4` 的交叉引用可找到 `0x48179a78`，其中包含有客户端时推迟关闭、上联丢失时恢复热点、失败后延迟 5 秒重试的分支。

重建版的设置保存在 NVS 的 `p4_mgmt/ap_auto_off`，旧配置默认关闭。上联 STA 取得 IPv4 且热点连续空闲 5 分钟后，Wi-Fi 切为 STA。禁用功能或上联断开后恢复 AP/STA。`GET /wifi/status` 提供 `apAutoOffEnabled`、`apDisableInSec` 和本机是否可用。管理服务仍绑定于热点接口，因此热点关闭期间管理页不可达。C 模拟和 Chromium 已覆盖设置读写路径、计时、关闭及恢复逻辑，实际 P4/C5 射频切换仍待板上验证。

0.39.0 从原版 `/wifi/status` 回调 `0x48084f4e` 及状态构造函数 `0x4804cb52` 恢复实际连接的 SSID、BSSID、信道、频段、RSSI、样本年龄及连接和断开计数。重建版用 ESP-IDF 的 `esp_wifi_sta_get_ap_info` 读取当前上联，按连接代数作两秒缓存。扫描中、应用 Wi-Fi 设置期间、断开或读取失败时标记无线样本不可用，避免沿用前一个接入点的数据。网页显示实际关联的 SSID，未关联时显示已保存的 SSID。计数随本次启动累积。C 模拟和 Chromium 验证了缓存、切网、数据编码及页面显示，真实 C5 样本仍待板上验证。

0.40.0 对照原版 `/wifi/status` 的 `configurationState` 和写入函数 `0x4808a1b4`，恢复配网存储诊断。启动时尝试把早期重建版的独立 `sta_ssid`、`sta_password` 或不含模式的 `sta_credentials` 转成当前的配网记录。迁移失败时继续读取旧配置，下次启动可再尝试。网页区分尚未配网、已保存、旧记录、迁移失败、记录无效和读取失败。`configurationGeneration` 统计本次启动写入成功的配网记录，`configurationGenerationScope` 表明统计范围。NVS 布局保持与前几版重建镜像兼容。原版另有自己的带持久代数的 `B40NET/recordV1` 格式。C 模拟和 Chromium 已验证读取、迁移失败、保存、断开及忘记流程。

### 本地固件更新页面

0.24.0 对照原网页的本地上传和槽位切换流程，接入 `/ota/status` 与 `/ota/slot` 查询。上传时选择应用镜像 `firmware.bin`，并填写整个文件的 SHA-256。管理热点使用普通 HTTP，页面采用从构建校验记录复制哈希的方式。页面先向 `/ota/start` 申请上传，再用返回的令牌将原始二进制送至 `/ota/upload`。设备确认写入并校验后，页面显示镜像已暂存。用户单独点击切换时，页面提交所显示备用槽的地址及设备验证所得的镜像摘要，由设备重新校验并决定是否重启。

没有启用本地 OTA、当前镜像仍待启动验证或已有写操作时，页面禁用相关操作。若设备报告有待上传的会话，可以主动取消。提交失败或超时后需要刷新槽位核对，页面不会自动重试写操作。Chromium 用模拟接口验证了禁用状态、取消会话、文件哈希格式、令牌更新、原始二进制上传和独立切换。实际分区写入及重启仍待上板验证。

### 崩溃转储状态

0.25.0 恢复 `GET /coredump/info` 的只读状态查询。原镜像在 `0x480a6bfa` 附近注册路由，回调为 `0x480d39f0`。参考 LineFlash 的 `0xff0000` 至 Flash 末尾是 64 KiB 转储分区，取样时为空。重建版启用 ESP-IDF 的 Flash 转储功能。接口先检查长度及 SDK 的完整性校验，成功后才返回大小、整个转储的 SHA-256 和当前启动会话 ID。页面区分空分区、有效转储、校验失败和未启用。

0.34.0 从 `0x480d39f0` 恢复 `summaryAvailable`、`summaryResult`、`crashedTask` 和 `crashedAppElfSha256Prefix`。重建版用 ESP-IDF 的 `esp_core_dump_get_summary` 读取通过完整性校验的镜像，将 ELF 哈希前缀与当前启动会话 ID 分开报告。网页区分有效转储、摘要可读和摘要不可用。原版的 `panicReason` 来自另一处状态，仍待核实。C 模拟和 Chromium 已验证响应，真实转储仍待板上验证。

本机 C 模拟覆盖有效转储、空分区、缺失分区、异常长度或地址、校验失败和读取错误。Chromium 验证了按需查询和各状态显示。镜像位于 `artifacts/0.25.0`，实体板卡上的转储生成及保留尚未验证。

### 管理 HTTP 诊断

0.26.0 恢复管理服务的 `GET /health` 与 `GET /web_metrics`。原版路由回调分别位于 `0x480f0cde` 和 `0x48088658`。重建版的 `/health` 带有 `scope: management_http`，报告管理热点及当前启动会话。原版跨子系统的健康判定仍待恢复。`/web_metrics` 记录 `/status_fast` 与 `/system_status` 的构建和发送耗时，最多保留最近 24 条。

0.35.0 将 `/system_status?tasks=1` 的分块响应纳入同一历史。原回调输出的 `bytesWritten`、`writeCalls`、`zeroWriteCalls`、`partialWriteCalls`、`writeObserved`、`complete` 和 `timedOut` 由重建版在 ESP-IDF HTTP 套接字发送回调中采集。`bodyBytes` 是交给 HTTP 层的正文字节数，`bytesWritten` 是套接字实际接受的字节数，包含 HTTP 头和分块帧开销。失败时记录已尝试的正文与实际写入量。`chunked` 区分分块和普通发送，`writer` 继续表示 ESP-IDF 的 `standard` 写入路径。通过 C 模拟验证了完整发送、短写、零写入、超时及历史覆盖。实际板端发送仍待验证。

0.36.0 对照原版 `/system_status` 回调 `0x480a319e`，恢复网页可见的 `loops.web.lastHandleUs`、`loops.web.maxHandleUs` 及快照时间。原回调把网络故障放在 `memory.networkFault`。重建版在该对象下新增 `hostedTransport`，使用 ESP-Hosted 的链路建立、断开及故障事件报告 P4–C5 状态和本次启动以来收到的故障次数及时间。原版的 SDIO 流缓冲区故障和跨启动存档是独立机制。C 模拟覆盖事件和响应，Chromium 验证页面显示。实际板端事件仍待确认。

0.37.0 从原版故障快照 `0x4817f974` 追到 RTC 写入 `0x4ff2f038` 和启动时读取 `0x4817f706`。重建版将本次启动首个收到的 P4–C5 故障写入 RTC，保留发生时间、启动会话 ID 和当时固件的 ELF SHA-256。重启时核对标记、校验和及标识格式，读取后清除原记录。冷启动不采用 RTC 旧记录。`memory.networkFault.hostedTransport.previous` 提供上一启动的故障详情，网页显示故障发生于该次启动后多久。实际保留行为仍待在板上验证。

[路由对照表](../analysis-P2.3.0.3/route-inventory.tsv) 从 Ghidra 已定位的注册函数提取，保留了原版注册选择值与回调地址。重建栏仅表示已注册的同名入口。

### 诊断报告导出

0.27.0 按原版诊断导出流程汇总已重建的四个来源。页面依次读取 `/web_metrics`、`/system_status?tasks=1&history=1`、`/health` 和 `/coredump/info`，在浏览器中生成 JSON。报告记录各次查询耗时、失败原因和能够确认的启动会话 ID。采集来自不同启动会话的数据时标记 `mixed`，部分来源不可用或会话缺失时标记 `unverified`。全组查询失败时不生成空文件。报告包含转储状态及摘要哈希，转储二进制下载属于原版尚待恢复的功能。

0.38.0 对照原网页的 `fetchStatusJson`、`snapshotWebClientMetrics` 和 `captureWebTransportEvidence`，在导出报告中增补 `clientWebMetrics`。页面保留最近 48 条本地 GET，区分等待响应头、读取正文、解析和总耗时。`actualBytes` 是浏览器读到的正文字节数，分块响应的 `expectedBytes` 可为空。浏览器指标保存路径、耗时、字节数和固定错误分类，诊断响应数据仍位于原来的 `sections`。在 Chromium 中验证了历史覆盖、UTF-8 和分块字节数、失败分类、诊断报告以及 POST 不进入记录。

本机 Chromium 模拟覆盖顺序采集、同一启动会话、会话混合、部分失败、全部失败和生成下载文件。编译产物位于 `artifacts/0.27.0`。板上请求耗时和导出行为尚未实测。

### 管理重启与可达性

0.28.0 恢复管理设备的 `POST /reboot`。原版回调位于 `0x48147258`。重建版要求来自管理热点同源的空请求，在 OTA、热点改密、配网应用或扫描进行时拒绝重启。请求成功后延迟重启，并返回本次启动会话 ID。网页继续查询 `/health`，只在收到新会话 ID 后确认重启成功。原版面向板载应用的 CAN 停机和配置落盘流程仍待恢复。

原版 `/online/status.html` 与 `/online/connectivity_check.txt` 复用回调 `0x480d638a`，可达性分流由 `0x480d5f66` 判断，涉及请求 Host 和在线模式。这两个在线路由尚未接入重建版。`/reboot` 已通过本机 C 模拟和 Chromium 的断线、同会话及新会话确认测试。实体板卡重启尚未实测。

### 首次设置

0.29.0 恢复 `GET /onboarding/status` 和 `POST /onboarding/complete`。原版回调分别为 `0x480afbbc` 和 `0x480af3f2`。管理页读取完成标记及外部网络连接状态，允许用户先配网或离线完成。原版的 `new` 和 `later` 选项可保存，重复提交同一选项成功，改成另一个选项会得到冲突。原版以 `restored` 表示云恢复已完成，该状态仍待恢复。

重建版使用已有的默认 NVS 分区，单个 `p4_onboard/choice` 键同时记录选择及完成状态。原版反编译结果显示其使用 `p4_data` 和独立完成标记。本机 C 模拟验证了空 NVS、写入失败、重复提交和冲突，Chromium 验证了离线完成和保存失败后的恢复。板端 NVS 持久化仍待验证。

### 清除本地首次设置

0.30.0 恢复 `GET /factory-reset/status` 和 `POST /factory-reset` 的确认及状态流程。原版回调分别位于 `0x480d2d54` 和 `0x48175340`，采用设备号、会话令牌及带启动会话的请求编号。原网页注明保留 Wi-Fi 和云连接。

重建页的按钮标明“清除本地首次设置”。提交后先将请求写入 NVS，下一次启动时只移除重建版的首次设置标记。Wi-Fi 配置和固件槽位保留。页面要求输入本机设备号，只有设备号、请求编号和新启动会话均匹配时才确认完成。原版的驾驶员记录等更广擦除范围仍待恢复。

本机 C 模拟验证了错误令牌与设备号被拒、忙时拒绝、存储失败、重复提交、下一次启动执行和结果持久化。Chromium 验证了提交及重新连接后的确认流程。实体板卡的重启及 NVS 擦除尚未验证。

### 在线升级状态

0.31.0 对照原版回调 `0x480e9a66` 恢复 `GET /ota/online/status` 的 P4 和 Madrid 状态查询。接口区分外部 Wi-Fi 是否已获得 IP、在线升级源是否可用，以及本地上传或重启是否占用固件操作资源。兼容版本、实际构建版本和 ELF 摘要各自单列。当前升级源未配置，服务端版本、检查及安装行为仍待恢复。页面独立显示在线状态，本地 OTA 流程继续使用本地槽位和上传接口。

本机 C 模拟通过了默认家庭、参数校验、上游连接、资源占用和未配置状态。Chromium 验证了 P4、Madrid 和独立的读取错误提示。板上状态查询尚未验证。

### 升级检查入口与版本比较

0.32.0 对照原版 `/ota/online/check` 回调 `0x48086a3c` 恢复检查入口的前置判断。重建版验证管理热点同源请求、已有固件操作、上游网络及运行镜像的验证状态。满足前置条件时，仍会报告在线升级源未配置。原版二进制包含两个清单请求模板，分别指向 `/api/p4/ota/manifest` 与 `/api/p4/ota/madrid/manifest`，参数有设备号、硬件修订及板卡配置。授权、清单验签及在线安装链尚待核实。

原版版本比较函数 `0x48099566` 按数字比较三至四段版本，使用源提交 ID 区分同版本构建。重建版的本地槽位状态采用相同的数字比较规则，支持同一系列的 `P` 前缀版本及纯数字重建版本。同版本时用已校验的应用描述所含 ELF 摘要区分构建。跨系列和无法解析的版本报告未知。C 模拟覆盖 13 种版本比较和六种入口条件，Chromium 重新验证了本地 OTA 暂存及独立切换，并确认备用槽显示版本关系。

### 离线核对在线升级清单

Ghidra 中，`0x480b626c` 检查清单的响应长度，上限为 8192 字节，并要求接收长度一致。随后解析顶层 `ok` 和 `release`，在 `0x4809997e` 校验发布字段。P4 发布项包含版本、板卡配置和修订、源提交及干净标记、镜像大小、芯片修订范围、镜像地址、镜像 SHA-256 和 ELF SHA-256。发布 ID 与镜像 SHA-256 一致。解析后还经过 `0x480b60d8` 的授权检查，授权不匹配时报告 `firmware_grant_mismatch`。目前尚未确认清单独立签名的格式。

本地脚本 [verify_ota_manifest.py](tools/verify_ota_manifest.py) 对照给定的 P4 清单、目标板卡和应用镜像做离线核对。它校验 HTTPS 来源、镜像路径、整文件摘要、ESP32-P4 镜像头、芯片修订、应用版本和 ELF 摘要。运行时需要显式传入 `--profile`、`--hardware-revision`、`--chip-revision` 和 `--origin`。核对结果说明本地文件与输入清单一致，发布授权和来源真实性仍需独立验证。

验证使用原始 OTA 样本和合成清单，覆盖一致样本，以及篡改、错误目标、版本或摘要不符、来源及路径不符、重复键和超长清单等 14 个拒绝用例。此次新增离线工具，ESP32-P4 镜像基线仍为 `0.32.0`。
