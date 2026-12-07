# ESP32-P4 Firmware Rebuild (`v0.59.0`) 整体架构与调用关系

本文档梳理 `firmware-rebuild/main/` 的分层架构、启动初始化顺序、FreeRTOS 任务拓扑，以及核心 CAN RX/TX 控制环路与 Web 管理接口的调用关系。

---

## 1. 整体分层架构图

```mermaid
flowchart TB
    subgraph HW["硬件与底层驱动层 (ESP-IDF v6.1.0)"]
        TWAI["3x TWAI/CAN 总线 (Bus 0/1/2)"]
        NVS["NVS / SPIFFS 存储"]
        WIFI["Wi-Fi AP/STA + ESP-Hosted (C5)"]
        TEMP["片上温度 / GPIO / I2S"]
    end

    subgraph DRV["总线与板级运行时层"]
        CANBUS["can_bus.c<br/>can_rt_task (Core1, Prio6)<br/>can_bg_task (Core0, Prio3)"]
        BOARD["board_boot / board_runtime<br/>board_temperature / board_error_log<br/>spiffs_storage / hosted_diagnostics"]
    end

    subgraph TAP["CAN RX Tap 四路分发消费者"]
        TESLA["tesla_can.c<br/>车身/智驾状态解码<br/>0x118/0x293/0x399/0x3F5<br/>0x20E/0x22E/0x31A/0x3C2/0x30A/0x679"]
        CTRL["can_control_loop.c<br/>can_ctrl_task (Prio5)<br/>24深度队列 + 周期调度"]
        GW["can_gateway.c<br/>can_gw_task (Prio4)<br/>跨总线网关过滤转发"]
        REC["can_recorder.c<br/>CAN 报文录制"]
    end

    subgraph LOGIC["核心控制算法与编码器"]
        HELPERS["can_helpers.c<br/>0x257 车速 / 辅助信号"]
        SM["fsd_dnd_sm.c<br/>fsd_auto_start_sm_step<br/>fsd_dnd_calc_step<br/>fsd_dnd_evaluate_0x3c2"]
        ENC["can_tx_encoder.c<br/>0x3C2 / 0x102 / 0x36B / 0x3A1<br/>0x293 / 0x30A 帧改写与校验"]
    end

    subgraph BIZ["业务配置与外设管理层"]
        FEAT["vehicle_features.c<br/>FSD/泊车/防压线开关"]
        CABIN["vehicle_cabin.c<br/>氛围灯(0x679)/座椅/DND参数"]
        PROTO["vehicle_protocol.c<br/>协议版本与活跃配置"]
        PERIPH["audio_prompt.c / ble_obstacle.c"]
    end

    subgraph WEB["HTTP 服务与远程管理层 (max_uri_handlers=144)"]
        HTTPD["main.c (esp_http_server)"]
        AUTH["management_auth.c<br/>登录/登出/device/identity"]
        CLOUD["management_cloud.c<br/>云同步 / fsd_records*"]
        OTA["firmware_online_status.c<br/>manifest_verify(P-256) / slots / boot_health"]
        UI["dashboard.c (dashboard.html)<br/>web_diagnostics.c"]
    end

    TWAI <--> CANBUS
    NVS <--> BOARD
    WIFI <--> HTTPD
    TEMP --> BOARD

    CANBUS -- "can_bus_register_rx_tap()" --> TESLA
    CANBUS -- "can_bus_register_rx_tap()" --> CTRL
    CANBUS -- "can_bus_register_rx_tap()" --> GW
    CANBUS -- "can_bus_register_rx_tap()" --> REC

    TESLA -- "tesla_can_snapshot()" --> CTRL
    HELPERS -- "can_helpers_snapshot()" --> CTRL
    FEAT -- "vehicle_features_get_flags()" --> CTRL
    CABIN -- "vehicle_cabin_get_fsd_dnd_cfg()" --> CTRL

    CTRL --> SM
    CTRL --> ENC
    ENC -- "can_bus_transmit() [受tx_allowed门控]" --> CANBUS
    GW -- "can_bus_transmit()" --> CANBUS
    CABIN -- "0x679 [受tx_allowed门控]" --> CANBUS

    CABIN --> PERIPH
    HTTPD --> AUTH & CLOUD & OTA & UI & FEAT & CABIN & PROTO & TESLA & CTRL & CANBUS
```

---

## 2. 启动初始化调用链 (`main.c -> app_main`)

`app_main()` 按以下严格顺序初始化基础服务、CAN 子系统、业务配置与 HTTP 服务：

```text
app_main()
 ├── 1. 板级与网络基础
 │    ├── board_boot_start()
 │    ├── management_factory_reset_init()
 │    ├── firmware_boot_health_start()        // 启动 ota_boot_health 任务防回滚
 │    ├── esp_netif_init() + esp_event_loop_create_default()
 │    ├── hosted_diagnostics_start()
 │    ├── board_temperature_init() + board_runtime_start()
 │    ├── wifi_provisioning_migrate() + spiffs_storage_init()
 │    ├── board_error_log_init()              // 启动 errlog_flush 任务
 │    └── firmware_manifest_verify_init()     // 加载 ECDSA P-256 验签公钥
 │
 ├── 2. 外设与管理服务
 │    ├── audio_prompt_init()                 // 启动 audio_tts 任务
 │    ├── ble_obstacle_init()
 │    ├── management_auth_init()
 │    └── management_cloud_init()
 │
 ├── 3. CAN 总线与控制引擎
 │    ├── can_bus_init()                      // 启动 can_rt (Core1) & can_bg (Core0)
 │    ├── can_recorder_init()                 // 注册 recorder_rx_tap
 │    ├── can_gateway_init()                  // 启动 can_gw，注册 can_gateway_rx_tap
 │    ├── vehicle_protocol_init()
 │    ├── vehicle_features_init()             // 加载 NVS 功能开关
 │    ├── vehicle_cabin_init()                // 加载座舱/FSD/DND/氛围灯配置
 │    ├── can_experiment_init()               // 启动 can_exp_tx (Core1)
 │    ├── tesla_can_init()                    // 注册 tesla_rx_tap
 │    └── can_control_loop_init()             // 注册 can_control_rx_tap，启动 can_ctrl
 │
 └── 4. 网络与 HTTP 服务
      ├── management_network_start()          // 启动 AP，等待 netif up
      ├── httpd_start(&server, config)        // max_uri_handlers = 144
      ├── management_network_start_ap_auto_off(server)
      └── httpd_register_uri_handler(...)     // 注册全部 Web/API/OTA/CAN 路由
```

---

## 3. 核心 CAN RX → 决策 → TX 调用关系

### 3.1 FSD 自动起步与免打扰 (`can_control_loop.c`)

1. **RX 入口**：`can_bus.c` 收到 TWAI 帧后依次回调所有注册的 `rx_tap`：
   - `tesla_rx_tap()` 更新全局车辆状态 `tesla_can_state_t`（档位 `0x118`、DAS `0x399`、转向拨杆/车灯 `0x3F5`、安全带 `0x30A`、氛围灯 `0x679`、泊车 `0x293`、USS `0x20E/0x22E` 等）。
   - `can_control_rx_tap()` 将帧送入 `ctrl_queue`（深度 24）唤醒 `can_ctrl_task`。
2. **状态机评估**：`can_ctrl_task` 调用 `update_fsd_dnd_state_machines()`：
   - 读取 `tesla_can_snapshot()`、`can_helpers_snapshot()`（获取 `0x257` 车速）、`vehicle_features_get_flags()`、`vehicle_cabin_get_fsd_dnd_cfg()`。
   - 调用 `fsd_auto_start_sm_step(&fsd_auto_ctx, &a_in)` 计算 FSD 自动起步状态（`IDLE -> ARMING -> WAIT_CONFIRM -> READY / INHIBIT`）。
   - 调用 `fsd_dnd_calc_step(&dnd_sm_ctx, &d_in)` 与 `fsd_dnd_evaluate_0x3c2(&dnd_0x3c2_plan, ...)` 计算免打扰窗口及 `0x3C2` 发送计划。
3. **安全门控发送 (`TX Gate`)**：
   - 所有实际发包均必须满足：`armed && can_bus_tx_allowed() && !can_bus_is_quiesced()`。
   - 若处于默认的 `listen-only` 模式，仅更新状态统计与 `tx_blocked_listen_only` 计数，不会向总线写帧。
   - 条件满足时：
     - `0x3C2` 免打扰计划通过 `can_bus_transmit(1, 0x3C2, false, dnd_tx_data, 8, 5)` 发送；
     - 其余受控帧（`0x3C2`/`0x102`/`0x36B`/`0x3A1`）通过 `submit_rewritten_if_allowed()` -> `can_tx_submit_rewritten()` -> `can_tx_rewrite_frame()` -> `can_bus_transmit()` 发送。

### 3.2 独立帧改写与触发路径

- **自动泊车 `0x293`**：`tesla_rx_tap()` 解码 `0x95` 校验与 `autopark_mode/substate/flags`；`can_tx_rewrite_0x293_autopark()` 负责 `0x95` 校验、`d[3]` bit0 置位及 `d[6]` 高4位滚动计数；`/autopark/status` 与 `/autopark/control` 由 `vehicle_features.c` 暴露。
- **安全带 `0x30A`**：`tesla_rx_tap()` 解码 Bus 2 `0x30A` 占位与卡扣状态（2 帧 300ms 确认）；`can_tx_rewrite_0x30a_seatbelt()` 负责 `0x0D` 校验与未系状态改写。
- **氛围灯 `0x679`**：`vehicle_cabin.c` 通过 `vehicle_cabin_build_ambient_679_frame()` 构造 7 字节帧，在 `/ambient/config` 保存后由 `vehicle_cabin_send_ambient_679_if_allowed()` 受门控发送至 Bus 1。

---

## 4. 关键 FreeRTOS 任务清单

| 任务名 | 所属模块 | 优先级 / 核心 | 职责 |
|---|---|---|---|
| `can_rt` | `can_bus.c` | Prio 6 / Core 1 | 实时 CAN 收发与 RX tap 分发 |
| `can_bg` | `can_bus.c` | Prio 3 / Core 0 | CAN 总线恢复、状态统计与低频维护 |
| `can_ctrl` | `can_control_loop.c` | Prio 5 | 控制环路主任务（FSD/DND 状态机与周期发送） |
| `can_gw` | `can_gateway.c` | Prio 4 | 跨总线 CAN 网关转发 |
| `can_exp_tx` | `can_experiment.c` | Prio 4 / Core 1 | 实验性 CAN 发送任务 |
| `ota_boot_health` | `firmware_boot_health.c` | Prio 5 | OTA 启动健康检查与防回滚确认 |
| `online_ota` | `firmware_online_status.c` | Prio 4 | 在线 OTA 下载与安装工作线程 |
| `wifi_scan` | `wifi_scan.c` | Prio 3 | 异步 Wi-Fi 扫描 |
| `ap_password` | `management_network.c` | Prio 3 | 异步应用 AP 密码变更 |
| `audio_tts` | `audio_prompt.c` | Prio 3 | 语音提示播放 |
| `errlog_flush` | `board_error_log.c` | Prio 2 | 错误日志异步落盘 |
| `cpu_sample` | `board_runtime.c` | — | 双核 CPU 利用率采样 |
