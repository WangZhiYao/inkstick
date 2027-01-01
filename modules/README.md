# modules — inkstick 自研应用组件

inkstick 的业务与自研基础设施组件。与 vendored 驱动分目录存放：

- `components/`：从上游提取的板级驱动层与 vendored 第三方组件（见 [components/README.md](../components/README.md)），保持零改动（除已在补丁表登记的本地补丁）。
- `modules/`：inkstick 自研业务组件（本目录）。两者都是独立的 ESP-IDF component，由顶层 `CMakeLists.txt` 的 `EXTRA_COMPONENT_DIRS` 同时登记；`main/` 只保留组合根 `app_main.cpp`。

> ESP-IDF 的 component 是**构建/依赖单元**，不是「只放通用库」；业务模块（时钟、BLE/WiFi 配网、页面渲染、App 状态机）拆成 component 后可以用 `REQUIRES` / `PRIV_REQUIRES` 把依赖方向变成构建期约束，也可以单独做主机测试。组织方式参考 inkdesk 的 `components/<模块>/{include,源码,CMakeLists.txt}`；inkstick 因为另有一批 vendored 驱动，所以把自研组件单独放到 `modules/`，避免与上游代码的归属/同步边界混淆。

## 组件清单

| 组件 | 说明 |
| --- | --- |
| `core` | 共享纯类型与表单校验工具：`wifi_types.h`（设备命名/配对常量、`WifiPhase`/`WifiInfo`、错误文案）、`portal_form.{h,cpp}`（WiFi 凭据 / 时间设置表单校验；`time_settings` 与 `wifi_esp` 使用）；无 ESP-IDF 依赖，主机可测；已删除 `portal_json` |
| `clock` | 时间子系统：`wall_clock`、`time_settings`、`Clock` port、`esp_clock`（RTC / NVS / SNTP 适配器）；`time_settings` 依赖 `core` 的 `portal_form` |
| `wifi` | WiFi / BLE 配网服务：`WifiService` port（`wifi_setup.h`，含主任务 `rssi()` 查询）、`wifi_core` 纯状态机、`wifi_esp` ESP 适配器、`ble_prov.*`（NimBLE + 官方 `network_provisioning` 1.5.0 SESSION_ONLY、SRP6a 屏显 PIN、标准 GATT 端点 + 自定义 `device-token` endpoint、NVS 原子保存）；已删除 `portal` 组件 |
| `lan` | P1 LAN API：`LanService` port（`lan_service.h`）、纯协议/鉴权/JSON/`LanTokenCache`（`lan_protocol.*`）、纯请求核心/快照/时间保存握手（`lan_core.*`）、ESP 适配器 `esp_lan.cpp`（`esp_http_server` + `espressif/mdns` 1.16.1 + NVS token 主任务读取）；mDNS `_inkstick._tcp`、`X-InkPost-Token` 鉴权、`GET /api/v1/status`、`GET/PUT /api/v1/config/time`；线协议契约见 `modules/lan/include/lan_protocol.h` / `lan_core.h` |
| `assets` | 预渲染帧（`lightday.rle` / `ui.rle`）与 `dashboard_glyphs.bin` 打包进 `assets` 分区（`tools/pack_assets.py` → `build/assets.bin`，运行时 `esp_assets_partition.cpp` 查找分区并 mmap）；`assets_image` INKA 容器解析、`assets_manifest.h`、`frame_store`、`glyph_font` |
| `ui` | 视图契约 `app_types.h`、`ui_geometry`、`ui_renderer`、`ui_display` port 与 `esp_ui_display` 适配器 |
| `sound` | 界面音效与 SOUND 开关（NVS 持久化） |
| `app` | 深 `App` 状态机（`app.{h,cpp}`）+ 生产 `EspPlatform` 适配器（`esp_platform.{h,cpp}`） |

## 依赖方向（无环）

```text
main -> app, assets, clock, wifi, lan, ui, sound, sticky_hal(vendored)
app -> core, ui, clock, wifi, lan (PRIV: sound, sticky_hal, esp_timer)
lan -> core, clock (PRIV: esp_http_server, espressif__mdns, nvs_flash, esp_hw_support, esp_app_format)
ui -> core, clock, assets, sticky_hal
wifi -> core, clock (PRIV: espressif__network_provisioning, protocomm, bt, esp_wifi, esp_netif, esp_event, nvs_flash, esp_timer)
clock -> core (PRIV: sticky_hal, nvs_flash, esp_netif, esp_timer)
assets -> sticky_hal (PRIV: esp_partition)
sound -> (PRIV: sticky_hal, nvs_flash)
core -> (无)
```

## 约定

- 每个组件一个目录：`include/` 放公共头，源码与 `CMakeLists.txt` 放组件根目录；用 `idf_component_register` 显式声明 `SRCS` / `INCLUDE_DIRS` / `REQUIRES` / `PRIV_REQUIRES`。
- 托管依赖声明在**使用方组件**的 `idf_component.yml`（例如 `modules/wifi/idf_component.yml` 声明 `espressif/network_provisioning ^1.5.0`，其依赖 `espressif/json_generator` 2.1.0 一并进入 `managed_components`；`modules/lan/idf_component.yml` 声明 `espressif/mdns ^1.16.1`；`modules/ui` 已移除 `espressif/qrcode` 与 `idf_component.yml`）；`main/` 不再维护集中式依赖清单。
- 跨组件 include 只能通过对方 `include/` 的公共头；依赖方向按上图保持无环。
- 源码/头文件位置与接口说明见 [ARCHITECTURE.md](../ARCHITECTURE.md)；分层、模块边界与变更映射以 [ARCHITECTURE_STANDARDS.md](../ARCHITECTURE_STANDARDS.md) 为准。
- 主机测试入口 `tests/host/run_tests.sh` 先运行 `tools/check_component_boundaries.py`（解析组件 `CMakeLists.txt`，检查未声明的跨组件 include / 私有头 include / 循环依赖），再编译；`main/` 不再提供 include 路径。
