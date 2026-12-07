# ESP32-P4 (`P2.3.0.3`) RV32 二进制级反汇编与可信度审计报告

> 依据 `analysis-P2.3.0.3/p4-import.elf`（`riscv32-esp-elf-objdump` 直接反汇编）与 `firmware-rebuild/main/dashboard.html` 前端校验源码核查。

---

## 1. `FUN_ram_480fd3d8` (`0x3EE` / `0x3E8`) 与 `FUN_ram_480fd016` 核查

- **CAN 帧结构偏移**（经 `FUN_ram_48074f78` 与 `FUN_ram_480fd3d8` 双重交叉确认）：
  - `+0x00`: `uint32_t id`
  - `+0x04`: `uint8_t dlc`
  - `+0x05..+0x0C`: `uint8_t data[0..7]`
  - `+0x0D`: `uint8_t bus_mask`（`1`=bus0, `2`=bus1, `4`=bus2）
- **`0x3EE` 位级修改偏差实锤（高危）**：
  - 在 `FUN_ram_480fd3d8`（`can-tx-core-decompile.txt:1545-1565`）中，`uStack_f0` 对应 `param_2[2]`（小端 `data[3..6]`）。
  - 执行 `uStack_f0 = CONCAT13(bVar11, CONCAT12(bVar10 & 0xfc | bVar7, ...)) | 0x400080` 时：
    - 其中 `bVar10` 为 `uStack_f0._2_1_`（`data[5]`），`bVar11` 写入 `data[6]`；
    - 常量 `0x00400080` 按小端序作用在 `data[3..6]` 上：**byte 0 (`data[3]`) `|= 0x80`**，**byte 2 (`data[5]`) `|= 0x40`**（并写入 `(data[5] & 0xFC) | bVar7 | 0x40`），**byte 1 (`data[4]`) 保持原值不变**。
  - **原有缺陷**：`firmware-rebuild/main/can_helpers.c` 第 122 行误写为 `tx_out->data[4] |= 0x80u`，既破坏了 `data[4]` bit7，又漏置了 `data[3]` bit7；且 `tools/test_can_helpers_and_gw.py` 复制了同一错误。
- **`FUN_ram_480fd016`（`0x480fd016..0x480fd230`）反汇编结论**：
  - 返回 12 字节结构体 `out`：
    - `out[0]` (`enabled`): 需总功能开关 `*(ctx_root + 0x1591) != 0`、`*(ctx_root + 0x1572) == 1`、非 quiesced、`FUN_ram_480589ec` 档位/DAS 状态满足（`byte1 == 4 && (flags & 1) == 0`）、非抑制期、`0x4ff73850 & 3 == 3`。
    - `out[2]` (`mode_bits`): 默认初始化为 `1`（`lui a1, 0x10; sw a1, 0(a0)` -> `byte[2] = 1`），若有帧内/上下文覆写（`frame[18]/frame[19]` 或 `ctx[462]`）则取之，否则保留 `1`。
    - `out[3]` (`uStack_104._3_1_`): 若 `out[0] != 0`，读 `frame[14]` 与限速 `s6`；非零时取 `FUN_ram_480589ec` 输出的标志。
    - `out[4..5]`: `bVar7` 由 `uStack_100` 低字节判定（`0 -> 3`, `!=0 -> 1`）。
    - `out[6..7]` (`limit_kph`): `raw in 1..30`（`s6 - 1 <= 29`）时 `raw * 5`，优先取 `0x2F8`（`2500ms` 窗口），次选 `0x39B`/`0x399`。
    - `out[8..11]`: `target_kph` 相关值（`ctx[912] ? ctx[844] : 0`），并在 `0x3EE` 计算 `uVar13 = (uStack_fc / 100) + (uStack_fc % 100 > 49)`。

---

## 2. `FUN_ram_4807c66a` (`can_gateway_filter`) 调用链核查

通过扫描 `p4-import.elf` 全代码段，确认 `FUN_ram_4807c66a` 仅有 **2 个调用方**：
1. `0x4812857a`（CAN RX 状态更新路径）：
   - `jal 0x4807c66a` 后执行 `bnez a0, 0x481283e8`；若返回 `0` 直接恢复寄存器 `return 1`（跳过后续更新）；若返回非 `0` 进入 `0x481283e8` 本地记录/热 ID 处理。**无跨总线发送逻辑。**
2. `0x481598f6`（主 RX 分发函数 `FUN_ram_4815910c`）：
   - `jal 0x4807c66a` 后执行 `beqz a0, 0x48159292`；若返回 `0` 直接丢弃/跳过本帧；若返回非 `0` 进入本地解码流程。**无跨总线直接镜像广播逻辑。**

- **重大安全结论**：
  - 原版 `FUN_ram_4807c66a` 本质上是 **RX 白名单去重与 2500ms 保鲜过滤器**，并不是跨总线盲目广播转发器。
  - `can_gateway.c`（`v0.56.0`）新增 `can_gw_task`，将 `0x679`/`0x145`/`0x255` 等在多条总线上均有映射的 ID 收到后直接向其余总线调用 `can_bus_transmit()` 转发，开启 TX 后极易引发**总线仲裁冲突或跨总线回环风暴**，必须默认关闭跨总线盲广播转发，仅保留 RX 过滤统计语义。

---

## 3. `FUN_ram_48074f78` (`can_tx_rewriter`) 调用链与 `action_mask` 核查

扫描全代码段确认 `FUN_ram_48074f78` 共有 **3 个调用方**：
1. `0x4811dab0`：读取 `*(s1 + 0x934d)`、`*(s1 + 0x934f)`、并将 `*(s1 + 0x9351)` 作为 `a2` (`action_mask`, `param_3`) 传入。
2. `0x4811e43a`：读取 `*(s0 + 0x5d1)`、`*(s0 + 0x5d3)`、并将 `*(s0 + 0x5d5)` 作为 `a2` (`action_mask`, `param_3`) 传入（`s0` 即 `ctx + 0x8d7c`，`0x8d7c + 0x5d5 == 0x9351`）。
3. `0x480ba1ec`：实验/旁路校验路径，读取 `*(s0 + 212)` 作为 `action_mask` 传入并对比校验帧内容。

- **对应缺陷**：
  - `can_control_loop.c`（`v0.56.0`）的 `compute_action_mask()` 将 `flags->rear_fog_enabled` 直接映射到 `CAN_TX_ACTION_TERTIARY` (`bit 2`)，从而导致开启后雾灯功能时会误改写 Bus 1 的 `0x102` 和 `0x3A1`。这属于无二进制依据的启发式臆测映射，必须移除。
  - `action_mask` 的真实 3 个 bit 来源于配置结构经 `0x4ff30918` 周边状态机同步至 `0x9351` 的位掩码；在未完成全部状态位偏移逆向及实车录包对拍前，不应将灯光类外设标志映射到核心转向/车控重写位。

---

## 4. `HANDOFF.md` 遗留停点：OTA 在线清单信任根与验签 (`0x48098d8e` / `0x480b626c` / `0x4816d0c0`)

- **默认云端端点（`.rodata @ 0x482973e9` 区域）**：
  - `https://119.28.188.189:8443`、`https://gjht.jzgmgw.com`
- **HTTP 客户端校验（`0x48098d8e` 与 `0x480990de`）**：
  - 强制 `https://` 前缀；拒绝含 `/`（路径）、`?`（查询）、`#`（片段）、`@`（userinfo）或空主机的 Origin。
- **独立签名验证实锤（`0x4816cf80..0x4816d146`）**：
  - 原固件在 `.rodata @ 0x482973e4`（长度 `179` 字节）硬编码了一把 **ECDSA P-256 公钥**：
    ```text
    -----BEGIN PUBLIC KEY-----
    MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEWjedk80/XvLXcUBtlORrwKhSg624
    jumVDeItjp69y4JUKnI732vpelxAuf37fUySK8jy6Km+i0tERRFot545vg==
    -----END PUBLIC KEY-----
    ```
  - 代码在 `0x4816d032..0x4816d13c` 先用 `mbedtls_sha256` 计算摘要，再调用 `mbedtls_pk_parse_public_key` (`0x481d4df0`)、`mbedtls_pk_can_do(..., ECDSA)` (`0x481d3656`) 与 `mbedtls_pk_verify(SHA256)` (`0x481d36d0`) 验证签名。
  - 结论：`firmware_manifest_verify.c` 采用 `mbedtls_pk_verify` 的路线与原版一致，且原版真实公钥已从 `.rodata` 提取确认。

---

## 5. 前端 `dashboard.html` 对 P0 接口的强校验规则提取

1. **`/health`**（`updateHealth()`）：
   - 读取 `tempValid`（必须为数字 `1`）、`tempLevel`（`0..2`）、`chipTempCx10`（十分之一摄氏度，如 `415` -> `41.5 °C`），以及 `level`/`rawLevel`/`reasonText`/`can0..2` 等字段；若 `tempValid !== 1`，主页「设备温度」直接显示「读取失败」。
2. **`/api/vehicle-protocol/config`**（`vehicleProtocolValidResponse()`）：
   - 必须包含：`ok: true`, `formatVersion: 4`, `automatic` (bool), `revision` (`1..0xffffffff`), `pendingReboot: false`, `pendingApply` (bool), `busy` (bool), `persistence` (`"stored"`/`"pending"`), `architecture` (`1|2`), `fsd` (`0|12|13|14`), `hardware` (`0|1|3|4`), `activation`/`gear`/`turn`/`lighting` (`0|1|2`), `activationCount`/`cachedActivationCount`/`resolvedActivationCount` (`0..2`)；
   - 嵌套对象 `active`（含 `architecture` 等 7 字段）、`resolved`（7 字段各自 `{value, conflict, source}`）与 `cachedArchitecture`（`{value, conflict:false, source}`，当 `value===0` 时 `source` 必须为 `"unknown"`）。
3. **`/driver_profiles`**（`drivers.find` / `driverFeatureGroups`）：
   - 需返回 `ok: true`, `activeDriverId`, `activeId`, `autoRecognitionEnabled`, `recognitionState`, `drivers[]` 数组。
4. **`/api/seat/scenes`**：
   - `occupiedSlot` 与 `emptySlot` 默认范围 `5..9`（有效槽位 `5..9` 或 `255`），包含 `ok`, `enabled`, `occupiedSlot`, `emptySlot`, `revision`, `persistence`。
5. **`/config/uss_radar`**（`applyUssRadarConfig()`）：
   - 必须包含 `ok`, `revision`, `persistence`, `gearUssDistancePreset` (`0..3`), `gearUssSdiBlockMax` (`0..511`), `gearUssSdiCautionMax` (`0..511`), `gearUssMinValidSdi` (`0..6`), `gearUssRadarBlockMaxRaw` (`0..255`)。
6. **`/ambient_config`**（`ambientValidResponseBase()`）：
   - 必须包含 `driverId` (`>=0`), `revision` (`>=0`), `ambientEnabled` (bool), `fsdCueEnabled` (bool), `zones`（**长度必须 === 6** 的 `{enabled,brightness,red,green,blue}` 数组）, `available` (bool), `blockedReason` (string), `persistence` (`"stored"`/`"pending"`)，以及成套的 `welcome*` (7 键) 和 `blindSpot*` (4 键) 或 `turnFollow*` (5 键)。


---

## 6. Ghidra 12.2 深度反编译：FSD 激活与免打扰（DND）完整调用链（2026-12-07）

使用本机安装的 Ghidra 12.2 `analyzeHeadless`（只读加载 `P4-Firmware-RV32.gpr`）导出以下归档：
- `fsd-activation-dnd-decompile.txt`（22 个核心/XREF 函数）
- `fsd-dnd-deep-decompile.txt`（16 个配置同步与状态机函数）
- `fsd-state-machines-decompile.txt`（7 个控制子状态机函数）
- `dnd-core-mask-decompile.txt`（4 个核心计算/门控函数）

### 6.1 FSD 激活完整调用链
1. **HTTP 配置写回与同步**：
   - `/fsd_activation/config` (`0x480d7174`)、`/fsd_auto_start/master` (`0x4813a79c`)、`/api/v14-activation-mode/config` (`0x4816c4a2`)、`/api/assist-mode/config` (`0x4816812e`) 修改全局配置结构体 `0x4ff66090`（锁 `0x4ff66058`），并调用 `FUN_ram_48137dd6` → `FUN_ram_48137cd4` → `FUN_ram_48137a96` 同步至运行上下文。
2. **控制循环与 `action_mask` 计算**：
   - `FUN_ram_4811d176`（预检）调用 `FUN_ram_480589ec` 校验挡位（Drive == 4）、DAS `0x399` 校验和、quiesce 与三路总线在线，随后调用 `FUN_ram_4811c85c`。
   - `FUN_ram_4811c85c` 通过 `FUN_ram_48078498` 读取配置（当 `fsd_activation_enabled == 0` 时直接清零激活与自动启动相关状态），并调用 `FUN_ram_480f1dfa`（结合 `FUN_ram_480c7544`）生成 32-bit 能力掩码 `param_1[0x16]` / `param_1[0x1a]` 及 `action_mask`（`ctx + 0x9351`）。
   - 同时依次驱动 4 个子状态机：`FUN_ram_48113b22`、`FUN_ram_4807cbd2`、`FUN_ram_48105200`、`FUN_ram_48105dc0`。
3. **帧重写与 `0x3C2` 激活确认子机**：
   - `FUN_ram_4811d968`（`tx_rewriter_caller_1`）与 `FUN_ram_4811e344`（`tx_rewriter_caller_2`）检查 `ctx + 0x934d` / `0x934f` 后将 `ctx + 0x9351` (`action_mask`) 传给 `FUN_ram_48074f78`（7 路核心帧重编码器）。
   - `FUN_ram_4811d968` 自身还维护一套 `0x3C2` 状态机（`param_1 + 0x740`，状态 `0..6`，600 ms 窗口内最多 3 次确认重发）。

### 6.2 免打扰（DND / 扭矩抑制）核心架构与遥测契约
1. **核心状态机**：`FUN_ram_4807cbd2` 内部调用 `FUN_ram_4805a48c` 计算 `phase`（`wait-das`, `arming`, `rest`, `corrective`, `pre-corrective-pause`, `verify`, `fault-hold`, `monitor-only`, `stability-verify`, `maintenance`）与 `blockReason`，并在满足使能与前置条件时构建/修改 `0x3C2` 帧。
2. **遥测输出（`GET /torque_nag/status @ 0x480879a0`）**：
   - 原版从 `0x4ff66328` 结构体输出完整遥测（含 `configuredEnabled`, `effectiveEnabled`, `pending`, `phase`, `blockReason`, `directionSource`, `dasSeen/Valid/Fresh/Hos/AgeMs`, `steeringAngleDeciDeg`, `observedTorqueCentiNm`, `targetTorqueCentiNm`, `lastTransmittedTorqueCentiNm`, `lastSourceAgeUs`, `oemFrameCount`, `dasFrameCount`, `txAccepted/Success/Failure`, `submitRejected`, `terminalTimeout`, `dropStale/Pending/OwnEcho`, `checksumReject`, `invalidTorqueReject`, `counterCollisions`, `lastCounterCollisionGapUs`, `lateReceipt`, `lastErrorFlags`）。
3. **本次 C 固件同步改进**：
   - `vehicle_features.c` 的 `torque_nag_status_handler()` 已补全上述全部遥测字段，`configuredEnabled` / `effectiveEnabled` / `phase` 真实联动 `fsd_activation_enabled` 与 `can_bus_tx_allowed()`；
   - `can_control_loop.c` 已接入 `flags->fsd_activation_enabled` 总门控（关闭时清空 `sub_a`/`sub_c` 并抑制 `PRIMARY`/`TERTIARY` 掩码）。


---

## 7. Ghidra 12.2 深度反编译：剩余车控模块 (`0x30A` / `0x679` / `0x3F5` / `B40FOG` / `B40P101`)

基于 `remaining-vehicle-decompile.txt` 与 `can-subsystems-decompile.txt` 确认：
1. **`0x30A` 主驾座椅与安全带（`FUN_ram_48128e64` @ `0x48128e64`, Bus 2, DLC=8）**：
   - 校验和：`sum = (uint8_t)(0x0D + d[0..6]) == d[7]`。
   - `driver_seat_occupancy_raw = d[0] & 0x07`；`driver_seat_buckle_raw = (d[0] >> 3) & 0x03`。
   - 安全带确认：300 ms 内连续 2 帧 `buckle == 1` 置位 `driver_seatbelt_confirmed`。
2. **`0x679` 氛围灯帧校验（`FUN_ram_48128e64`, Bus 1, DLC=7）**：
   - 帧头/标志掩码校验：`(((d[6] & 0x01) << 5) | (d[5] >> 3)) == 0x3F`，`(d[1] & 0x06) != 0x06`，亮度 `(d[5] & 0x7F) < 101`。
   - `/ambient_config`（`FUN_ram_4804a228`）在 `DAT_ram_4ff6574c` 置位时报告 `blockedReason: "ambient_tx_fault"`。
3. **`0x3F5` 转向/双闪灯（`FUN_ram_48128e64`, Bus 0, DLC=8）**：
   - 左转向：`d[0] & 0x03`（`1|2`）；右转向：`(d[0] >> 2) & 0x03`（`1|2`）。
4. **NVS 存储命名空间与校验（`FUN_ram_48060f42`）**：
   - 后雾灯与辅助灯光使用 `B40FOG`（`fog_brk`, `fog_rev`, `fog_pilot`, `fog_steady`, `fog_mild`, `fog_hard`）；
   - 电池预热使用 `B40P101`（`bpre_m`）；
   - 智驾核心参数块使用 `B40NAG`（`0x4e414750` `'NAGP'` + FNV-1a 校验）。
5. **本次 C 固件落地**：
   - `tesla_can.h` / `tesla_can.c` 已实装 `0x30A`（`0x0D` 校验和 + 300ms 两帧安全带确认）与 `0x679` 只读解析，并暴露于 `/api/can/telemetry`；
   - `vehicle_features.c` 的 `/autopark/status` 已接入 `id30aValid`、`driverSeatOccupancyRaw`、`driverSeatBuckleRaw` 与 `driverSeatbeltConfirmed`。
