# inkstick

![target](https://img.shields.io/badge/target-ESP32--S3-blue)
![ESP-IDF](https://img.shields.io/badge/ESP--IDF-6.1.1-red)

Seeed [reTerminal Sticky](https://www.seeedstudio.com/reTerminal-Sticky-p-6861.html)（ESP32-S3 磁吸电子纸）的独立社区固件。它把一块 3.97 英寸、800×480、四阶灰度的电子纸变成常亮的安静信息屏：开机即 **DASHBOARD**，用 InkPost 经 BLE 完成 WiFi 配网与配对（屏显 6 位 PIN + device-token），在线后经 P1 LAN API（mDNS + token 鉴权）读取状态并下发时区/NTP 配置，温湿度、电量与时间始终在眼前；ABOUT 里还藏着一套名为 **A LIGHT-DAY OF FACTS** 的星空卡片。

> [!NOTE]
> 本项目不是 Seeed 官方固件。板级驱动提取自 [OSHW-reTerminal-Sticky](https://github.com/Seeed-Projects/OSHW-reTerminal-Sticky) 并在本地做过最小补丁；来源、许可、补丁清单与同步方法见 [components/README.md](components/README.md)。

## 界面预览

![INKSTICK 界面总览：DASHBOARD、MENU、SETTINGS、ABOUT、POWER 菜单与 A LIGHT-DAY OF FACTS](docs/images/board.png)

## 功能

- **DASHBOARD**：开机即显示。大时钟（横屏 Bebas 222 px / 竖屏 Bebas 200 px）、日期与星期、横竖屏均显示 `WEEK <ISO 周> · DAY <年内日>`（竖屏第二行 / 横屏同一日期行）、SHT40 温湿度、电量/USB、刷新间隔与 NTP 状态；按 `1/5/15/30/60 MIN`（默认 5 分钟）自动重读传感器并重绘。
- **MENU / SETTINGS**：`AI` 短按进入 MENU（`DASHBOARD` / `SETTINGS`）；SETTINGS 提供 `WIFI` / `TIME` / `DEVICE` / `SOUND` / `ABOUT` 五行，双行版式，横屏同屏 4 行、竖屏 6 行窗口。`SOUND` 点按切换音效并写入 NVS，`DEVICE` 显示传感器、供电、WiFi、RTC 与 NTP 的 8 行实时状态；`ABOUT` 展示硬件规格、固件版本与 `THE DECK` 彩蛋入口。
- **BLE 配网**：`SETTINGS → WIFI → SET UP WIFI` 开启 BLE 广播 `INKSTICK-<MAC 后 3 字节大写 hex>`（例 `INKSTICK-99151C`），屏幕显示 6 位随机 PIN；InkPost 以 SRP6a（username 固定 `inkpost`）配对，读取扫描结果选网并下发凭证。凭证与 `device-token`（`inkstick-<12 位小写 hex MAC>` + 32 B 随机 token）在同一次 NVS commit 原子保存，开机自动连接、掉线自动重连；BLE 会话在电池供电 180 s 无操作或 600 s 硬上限后关闭（USB 供电无上限；安全会话建立后免 idle，硬上限仍生效）。自动触发仅首次开机无凭证（`NotConfigured`）与手动 `SET UP WIFI`（仅 `NotConfigured`/`Offline`）；在线设备拒绝开启 BLE（需先 `FORGET WIFI`，只清 WiFi 凭据、保留 token）。
- **TIME 设置**：`SETTINGS → TIME` 打开只读 TIME 信息页（标题 `TIME`，显示时区 / NTP / 刷新配置与 `SET TIME IN INKPOST`）。固定 UTC 偏移（15 分钟步进，默认 UTC+08:00）、两个 NTP 服务器（默认 `pool.ntp.org` / `ntp.aliyun.com`）和 DASHBOARD 刷新间隔由 InkPost 经 LAN API 下发（设备端只读，页面随新配置重绘）；SNTP 同步成功时写入 PCF8563（存 UTC）并标记时间可信。RTC 无效时显示 `--:--` / `--`，到达页保持锁定、关机按夜晚处理。
- **LAN API（P1）**：在线后广播 mDNS 服务 `_inkstick._tcp`（端口 80，`inkstick.local`，TXT `device_id` / `model` / `fw` / `proto=1`）；所有 `/api/v1/*` 要求 `X-InkPost-Token`（NVS `inkstick/device_token`，常量时间比较、重配对后主任务缓存刷新无需重启、绝不进日志）。接口仅三个：`GET /api/v1/status`（设备/固件/uptime、WiFi 连接/SSID/IP/RSSI、电池/供电，无数据用 null/ok:false/connected:false）、`GET /api/v1/config/time`、`PUT /api/v1/config/time`（完整时间配置，主任务 `Clock::setConfig` 保存成功后才 200，校验失败 400，保存失败 500）；其它路径 404；请求体上限 2048 B、响应均为 JSON。线协议见 `modules/lan/include/lan_protocol.h` 与 `modules/lan/include/lan_core.h`。日志导出/在线换网/内容/OTA 不纳入 P1；睡眠/关机前先停止 HTTP 与 mDNS。
- **电源管理**：`AI` 长按 2 s 打开 POWER 菜单（`SLEEP` / `POWER OFF` / `CANCEL`，默认 `SLEEP`）。`SLEEP` 先刷出 `SLEEPING.` 再深睡，`AI` 唤醒后回到 DASHBOARD；`POWER OFF` 需经 `POWER OFF?` 二次确认（默认 `CANCEL`），刷出按本地昼夜变化的 `POWERED OFF` 页后释放电源锁存。电池下整机断电，USB 供电时可能停在深睡。
- **A LIGHT-DAY OF FACTS**：`SETTINGS → ABOUT` 点按 `THE DECK` 进入的彩蛋卡片集，包含 24 张天文学卡片与 `HOUR 24` 到达页，横竖屏各一套预渲染四灰帧。`HOUR 24` 在有效本地时间 23:00 前锁定为 `STILL IN TRANSIT.`，23:00–23:59 解锁为 `THE SIGNAL ARRIVES.` 并响铃，00:00 重新上锁。
- **横竖屏切换**：IMU 姿态变化自动在横屏 800×480 与竖屏 480×800 之间切换；FaceUp / FaceDown 保持当前版式。
- **输入安全**：电子纸全刷需要 1–2 s，启动、刷新与自动重绘期间的输入会被丢弃，排队中的旧输入按 epoch 失效；长按 AI 也不会让更早的点击在 POWER 菜单或确认页上重放。
- **音效**：`SOUND` 为总开关（默认 ON，NVS 持久化），控制点按、按键与系统提示音；到站、睡眠、关机与 EXT1 唤醒有系统音。

## 硬件

| 部件 | 规格 |
| --- | --- |
| SoC | ESP32-S3R8，8 MB Octal PSRAM（80 MHz），32 MB QSPI Flash |
| 显示 | 3.97" 800×480 四阶灰度电子纸；SSD1677 / SSD2677 上电自动探测 |
| 触摸 | GT911 电容触摸（I2C0） |
| 按键 | `UP` / `DOWN` / `AI` 三键；`AI` 兼作电源键（长按 2 s） |
| 传感器 | SHT40 温湿度、LSM6DS3TR-C 六轴 IMU、PCF8563 RTC |
| 电源 | BQ27220 电量计、BQ25616 充电、750 mAh 电池、USB 在位检测 |
| 存储 / 音频 | microSD（与电子纸共享 SPI2）、PDM 麦克风、无源蜂鸣器 |
| USB | CH343，以 USB-CDC 枚举；Linux 下通常为 `/dev/ttyACM0`，无需 WCH 驱动 |

## 快速开始

### 构建与烧录

前置条件：ESP-IDF **v6.1.1**、一根 USB-C 数据线。工程固定目标为 `esp32s3`，硬件配置与分区分别在 `sdkconfig.defaults` 与 `partitions.csv` 中。

```bash
. $IDF_PATH/export.sh          # ESP-IDF v6.1.1
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

`idf.py build` 会先由 `tools/pack_assets.py` 生成 `build/assets.bin`（`lightday.rle` + `ui.rle` + `dashboard_glyphs.bin` 的 INKA 容器）；`idf.py flash` 会把固件烧到 `ota_0`（0x20000）并把这个资源镜像烧到 `assets` 分区（0x820000）。只更新资源可用 `idf.py assets-flash`；`idf.py merge-bin` 生成的合并镜像同样包含资源分区。改了分区表或从旧布局迁移后首次需要 `idf.py erase-flash flash`。

`sdkconfig` 与 `managed_components/` 不入库：首次构建会按各组件的 `idf_component.yml` 由组件管理器拉取依赖并生成配置（`modules/wifi/idf_component.yml` 声明 BLE 配网用的 `espressif/network_provisioning ^1.5.0`；`modules/lan/idf_component.yml` 声明 mDNS 发现用的 `espressif/mdns ^1.16.1`；`components/button/idf_component.yml` 声明其构建依赖 `cmake_utilities`；`sdkconfig.defaults` 已开启 `CONFIG_BT_ENABLED` / `CONFIG_BT_NIMBLE_ENABLED`；`managed_components` 含 `espressif__network_provisioning` 1.5.0、`espressif__json_generator` 2.1.0、`espressif__mdns` 1.16.1、`espressif__cmake_utilities`；`espressif/qrcode` 已移除，`dependencies.lock` 由 reconfigure 更新）。

> [!TIP]
> 串口设备不同时替换 `/dev/ttyACM0`；烧录前请先关闭占用串口的 `idf.py monitor`。

### 主机测试

`tests/host/` 不依赖 ESP-IDF 或硬件，覆盖纯模块与 `App` 状态机：

```bash
./tests/host/run_tests.sh
```

需要 `g++` / `gcc`、`python3`，以及已拉取的 `managed_components/`（`idf.py reconfigure` 或先完成一次 `idf.py build`）。共 13 个 suite（fail-closed，缺测试或套件清单不一致会失败；通过时输出 `All host tests passed (13 suites)`；`run_tests.sh` 会先运行 `tools/check_component_boundaries.py` 校验组件依赖声明），临时产物默认写入 `/tmp/inkstick-host-tests`，可用 `BUILD_DIR` 覆盖。

## 操作

| 输入 | 行为 |
| --- | --- |
| `UP` / `DOWN` | 在 MENU、SETTINGS、POWER 菜单与确认页移动高亮；在卡片页翻页 |
| 滑动 | 在 MENU、POWER 菜单与确认页移动高亮，在卡片页翻页；SETTINGS 忽略滑动 |
| 点按 | 执行 MENU / SETTINGS / POWER 菜单 / `POWER OFF?` 选项，触发 WIFI 页按钮；点按 ABOUT 的 `THE DECK` 进入彩蛋卡片 |
| `AI` 短按 | MENU 中进入选项；SETTINGS 中返回 MENU；子页中返回上级；WIFI 页 `Ble*` 配网会话中取消（`AI: CANCEL`），其余状态返回；POWER 菜单与确认页执行高亮项 |
| `AI` 长按 2 s | 打开 POWER 菜单（默认 `SLEEP`）；在 POWER 菜单或 `POWER OFF?` 内再次长按会被忽略 |

### 配网与校时

1. 进入 `SETTINGS → WIFI → SET UP WIFI`（或首次开机无凭证自动进入），屏幕显示 `BLE PAIRING`、`INKSTICK-<MAC 后 3 字节大写 hex>`、`PIN` 与 6 位数字、`WAITING FOR PHONE` / `ADD DEVICE IN INKPOST`。
2. 在 InkPost 添加设备里扫描该广播名，输入屏显 6 位 PIN（SRP6a，username 固定 `inkpost`）；设备回传扫描结果后选网并输入密码。
3. 设备回连成功（会话内最多 3 次；失败停 `BleFailed` 并保留会话与 PIN 供改密码/换网重试）→ 保存 WiFi 凭据与 device-token（同一次 NVS commit）→ InkPost 调用 `device-token` endpoint 取回 `device_id` + token；约 500 ms 后停止 BLE。连接成功后 30 s 未取 token 也停止 BLE（设备保持在线，但配对未完成需重新配对）。
4. `SETTINGS → TIME` 打开只读 TIME 信息页；时区 / NTP / 刷新配置由 InkPost 经 P1 LAN API `PUT /api/v1/config/time` 下发（设备端只读展示，页面随新配置重绘）。
5. 在线后同网可用 mDNS 发现 `_inkstick._tcp` / `inkstick.local`，带 `X-InkPost-Token` 请求 `GET /api/v1/status`、`GET/PUT /api/v1/config/time`；协议与错误码见 `modules/lan/include/lan_protocol.h` 与 `modules/lan/include/lan_core.h`。
6. BLE 会话在电池供电 180 秒无操作或 600 秒硬上限时自动结束（USB 供电无上限；安全会话建立后免 idle，硬上限仍生效）；`AI` 可随时取消。睡眠 / 关机前先停止 HTTP/mDNS（`LanService::shutdown`），再停止 BLE/WiFi/SNTP。
7. 在线设备（`Connected`/`Connecting`）拒绝开启 BLE：先在 WIFI 页 `FORGET WIFI`（只清 WiFi 凭据、保留 device-token）再重配。

## 项目结构

```text
main/                    组合根
  app_main.cpp           初始化顺序、NVS、装配 App 并运行
modules/                 自研应用组件（ESP-IDF component；公共头在各自 include/）
  app/                   深 App 状态机与生产 EspPlatform 适配器
  ui/                    视图契约（Layout / Screen / AppView）、命中几何、渲染器、PSRAM 逻辑帧
  assets/                预渲染 RLE 帧（lightday.rle / ui.rle）、帧解码、INKA 容器与 DASHBOARD 字形 atlas（打包进 assets 分区）
  clock/                 wall_clock / time_settings / Clock port / esp_clock（RTC / NVS / SNTP）
  wifi/                  WifiService port / wifi_core 纯状态机 / wifi_esp 适配器 / ble_prov（NimBLE + network_provisioning、device-token）
  lan/                   LanService port / lan_protocol（JSON·鉴权·token 缓存） / lan_core（快照与时间保存握手） / esp_lan（esp_http_server + espressif/mdns）
  core/                  共享纯类型（wifi_types）与 portal_form 表单校验工具
  sound/                 界面音效与 SOUND 开关
components/              vendored 驱动与板级驱动层（公共头见各自 include/）
  seeed_epaper/ gt911/ pcf8563/ bq27220/ button/ debug_logging/ sticky_hal/
tests/host/              主机测试、stub 与测试 runner
tools/                   pack_assets.py（assets 分区镜像打包）· check_component_boundaries.py
docs/images/             README 界面预览（视觉板，直接解码 modules/assets 中的帧与 glyph atlas 渲染）
partitions.csv           分区表：nvs / phy_init / otadata / 双 4 MB OTA 槽 / 16 MB assets / 7.9 MB storage
sdkconfig.defaults       目标、PSRAM、Flash、SNTP 与 BLE（NimBLE）配置基线
```

自研组件拆分与依赖方向见 [modules/README.md](modules/README.md)，vendored 驱动来源/本地补丁/上游同步方法见 [components/README.md](components/README.md)，模块地图与架构取舍见 [ARCHITECTURE.md](ARCHITECTURE.md)。

## 开发提示

- 新增自研代码放到对应 `modules/<模块>/`：公共头放 `include/`，源文件与 `CMakeLists.txt` 放组件根目录，并在 `idf_component_register` 里登记 `SRCS` / `REQUIRES` / `PRIV_REQUIRES`；如使用托管组件，在该组件的 `idf_component.yml` 声明（不要在 `main/` 声明）；`main/app_main.cpp` 只保留装配与初始化顺序。
- 设备端无网页 / SoftAP；BLE 配网逻辑放 `modules/wifi/ble_prov.*`（官方 `network_provisioning` 标准 GATT 端点 + 自定义 `device-token` endpoint；PIN / token / 密码不进日志，endpoint handler 不写 NVS、不记日志）。
- 命中框与按钮矩形统一在 `modules/ui/ui_geometry.cpp`，帧号统一在 `modules/assets/include/assets_manifest.h`；重排或新增预渲染帧时同步更新清单与主机测试。
- 自研模块日志使用 `esp_log` 和 `ink.<模块>` 标签（LAN 为 `ink.lan`：只打方法/路径/状态码/结果，token/密码/请求体不进日志）；修改后先跑 `./tests/host/run_tests.sh`，再执行 `idf.py build`；涉及硬件、驱动或电源流程的改动还需要在真机上确认启动日志与行为。

## 已知限制

- 分区表按 [docs/partition.md](../docs/partition.md) 预留双 4 MB OTA 槽、16 MB `assets` 只读资源分区与约 7.9 MB `storage` 可写数据分区；当前 `assets` 已存放 RLE 帧与 DASHBOARD 字形图集（`build/assets.bin`，1,739,402 B，运行时 mmap），固件不再内嵌这些资源（`inkstick.bin` = 0x166d40 / 1,469,760 B，4 MB 槽余量 65%，free 2,724,544 B / 0x2992c0）。首版不启用 OTA，固件直接烧录到 `ota_0`，OTA 流程尚未接入。
- 时区为固定 UTC 偏移，不处理夏令时；设备端 `SETTINGS → TIME` 只读，时区/NTP/刷新由 InkPost 经 P1 LAN API 下发（WiFi 配置走 BLE）；LAN 后端通道、日志导出、在线换网、内容/提醒/OTA 与其它配置项不在 P1。LAN 状态中 `battery.charging` 与 `external_power` 均来自充电器/USB 供电在位（当前硬件无独立充电电流/满电信号；读取失败为 false）；多台同型号设备 mDNS 主机名可能重名，App 按 TXT `device_id` 匹配。
- 真机验证记录（2027-01-02，`/dev/ttyACM0`，设备 `inkstick-3c0d0d99151c`）：LAN P1 已实测 mDNS/TXT、状态 200、无/错 token 401、未知路径/方法 404、时间配置 GET/PUT 的 400/200 与 SNTP 重启、NVS token 替换后旧 token 401 / 新 token 200（测试后恢复原 NVS）；BLE 配网 / SRP6a / device-token 本轮未重新真机验证（设备已有配对凭据），仍需自定义脚本、nRF Connect（GATT 检查）或 InkPost 实测；睡眠/关机后 mDNS/HTTP 停机与 BLE 重配对在线热切换未在真机触发（分别由 `test_app` 关机顺序断言与 `test_lan_core` token 轮换覆盖）。
- 工具页与状态页使用 5×9 ASCII 点阵字体，不显示中文。
- microSD 与 PDM 麦克风驱动已包含在 `components/`，但应用层尚未接入相应界面功能。

## License

Copyright 2026 inkstick contributors.

- 本仓库自研部分（`main/`、`modules/`、`tests/`、文档等）采用 **Apache-2.0** 许可，全文见 [LICENSE](LICENSE)。
- `components/` 中提取自 [OSHW-reTerminal-Sticky](https://github.com/Seeed-Projects/OSHW-reTerminal-Sticky) 的板级驱动与 `sticky_hal` 沿用上游 **MIT** 许可，全文见 [components/OSHW-reTerminal-Sticky-LICENSE](components/OSHW-reTerminal-Sticky-LICENSE)；`components/button` 沿用其 **Apache-2.0** 许可，见 [components/button/license.txt](components/button/license.txt)。
- 通过 IDF Component Manager 引入的 `espressif/network_provisioning`、`espressif/mdns`、`espressif/cmake_utilities` 为 **Apache-2.0**；ESP-IDF 自带 NimBLE / protocomm 为 **Apache-2.0**（随 IDF 提供）；`managed_components/` 不入库，首次配置/构建时会随组件拉取其许可文件。
- UI 字体 Russo One、Bebas Neue、Oswald 使用 **SIL Open Font License 1.1**；渲染脚本不把字体文件本身纳入仓库。

## 参考与致谢

- [reTerminal Sticky 产品页](https://www.seeedstudio.com/reTerminal-Sticky-p-6861.html)
- [OSHW-reTerminal-Sticky](https://github.com/Seeed-Projects/OSHW-reTerminal-Sticky)：板级驱动、原理图与出厂固件档案（MIT）
- [reTerminal Sticky 官方文档](https://www.seeedstudio.com/sticky/docs/zh/device-guide/esp-basics/)
- `espressif/network_provisioning`、`espressif/mdns`、`espressif/cmake_utilities`（通过 IDF Component Manager 管理）；ESP-IDF NimBLE / protocomm / esp_http_server
