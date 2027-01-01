# components — vendored 驱动与板级组件

本目录只存放从上游提取的板级驱动层与 vendored 第三方组件（`seeed_epaper` / `gt911` / `pcf8563` / `bq27220` / `button` / `debug_logging` / `sticky_hal`）；inkstick 自研业务组件在独立的 [`modules/`](../modules/README.md) 组件根目录，两者都通过顶层 `CMakeLists.txt` 的 `EXTRA_COMPONENT_DIRS` 参与构建。

本目录的官方驱动提取自 [Seeed-Projects/OSHW-reTerminal-Sticky](https://github.com/Seeed-Projects/OSHW-reTerminal-Sticky)，基线为 commit `7b47ebe`；上游采用 MIT 许可，全文见 `OSHW-reTerminal-Sticky-LICENSE`。`sticky_hal` 提取自上游 `examples/esp-idf/dashboard/main/`，并包含为 inkstick 做的本地补丁（见下表）。各组件沿用上游许可：`button` 保留其自身的 `button/license.txt`，其他组件目录内如有单独声明文件，以目录内文件为准。

> [!IMPORTANT]
> 业务逻辑放在自研组件（`modules/`）中，`main/` 只保留组合根 `app_main.cpp`。vendored 驱动目录保持零改动；确需修改时保持改动最小，并在「本地补丁」中登记；同步上游后重新运行主机测试与 `idf.py build`。

## 组件

| 组件 | 上游路径 | 说明 |
| --- | --- | --- |
| `seeed_epaper` | `examples/esp-idf/components/seeed_epaper` | 电子纸面板驱动：SSD1677 / SSD2677 / UC8179 上电自动探测，四阶灰度全刷、黑白全刷、黑白局刷 |
| `gt911` | `examples/esp-idf/components/gt911` | 电容触摸控制器驱动（坐标变换与手势在 `sticky_touch` 上层） |
| `pcf8563` | `examples/esp-idf/components/pcf8563` | RTC 芯片驱动 |
| `bq27220` | `examples/esp-idf/components/bq27220` | 电池电量计驱动（含 `sticky_battery_display` 辅助） |
| `button` | `examples/esp-idf/components/button` | `espressif/button` 组件的 vendoring，基于 4.1.6；基线已包含其 power-save ISR 修复 |
| `debug_logging` | `examples/esp-idf/components/debug_logging` | 日志辅助组件（`gt911` / `seeed_epaper` 依赖） |
| `sticky_hal` | `examples/esp-idf/dashboard/main` | 板级驱动层，见下 |

## sticky_hal

```text
sticky_hal/
├── pin_config.h          全部 GPIO / I2C 地址（板卡唯一事实来源）
├── app_event.{h,cpp}     输入事件队列与输入门控
├── board/                POWER_HOLD / POWER_LOCK 供电锁存 + 传感器共享 I2C1 总线
├── devices/
│   ├── sticky_display    电子纸（Canvas 帧缓冲，自动 180° 旋转）
│   ├── sticky_buttons    UP / DOWN / AI 三键（AI 长按 2 s 投递 EnterDeepSleep）
│   ├── sticky_touch      GT911 轮询；SwipeLeft / SwipeRight 与 Tap（按下点坐标）
│   ├── sticky_sht40      温湿度（CRC 校验）
│   ├── sticky_rtc        PCF8563 读写
│   ├── sticky_battery    BQ27220 电量
│   ├── sticky_charger    充电器使能 + USB 供电检测
│   ├── sticky_imu        LSM6DS3TR-C 姿态监测
│   ├── sticky_microphone PDM 麦克风
│   ├── sticky_buzzer     PWM 蜂鸣器
│   ├── sticky_sdcard     microSD（与电子纸共享 SPI2，挂载-读-卸载）
│   └── sticky_power      深睡（保持电源锁存）与真关机（释放 PWR_HOLD / PWR_LOCK）
└── ui/                   Canvas（四阶灰度 2bpp）+ 5×9 ASCII 点阵字体
```

本目录相对上游 `dashboard/main/` 只保留板级驱动与共享输入事件队列，去掉了 demo 的 `app/`、`pages/`、`main.cpp`、`idf_component.yml` 与 `ui/status_bar.*`；`CMakeLists.txt` 改为组件注册并只编译板级源文件。

### 初始化顺序

`main/app_main.cpp` 按下述顺序初始化（官方 demo 验证过的依赖关系）：

```text
board_init() → sticky_sht40_init(bus) → sticky_display_init()（创建 SPI2）
  → sticky_sdcard_init()（配置 SD 引脚并关闭 SD_EN）→ app_event_init()
  → sticky_buttons_init() → sticky_touch_init() → NVS 初始化
  → 其余外设与模块按需初始化
```

`board_init()`、`sticky_display_init()`、`app_event_init()`、`sticky_buttons_init()` 为必需；其他外设初始化失败只记录警告，不阻止启动。NVS 由 `main/app_main.cpp` 集中初始化，`sound_*`、WiFi 与 Clock 不各自调用 `nvs_flash_init()`。SD 卡与电子纸共享 SPI2，不要改变片选与上电顺序。

## 本地补丁

相对上游 `7b47ebe`，共 8 组、14 个文件。逐项同步时如发现上游已修复同一问题，以上游为准。

| 文件 | 本地改动 | 原因 / 同步注意 |
| --- | --- | --- |
| `seeed_epaper/CMakeLists.txt` | `REQUIRES driver` → `REQUIRES esp_driver_gpio esp_driver_spi` | ESP-IDF v6.1.1 不再由 `driver` 传递 gpio/spi 头文件；上游按 v5.4 编写 |
| `sticky_hal/ui/font.{h,cpp}` | 5×7 字格扩为 5×9，`FontGlyph.columns` 改为 `uint16_t`；重画 `g j p q y , ;` 等 7 个字形 | 为下延部（baseline row 6 以下）留出 rows 7–8，避免尾钩被压平 |
| `sticky_hal/app_event.{h,cpp}` | 从上游 `app/app_event.*` 提取并扩展：`AppEventTap` 随事件携带坐标；busy gate 丢弃处理期间的 Tap/Refresh/导航；`app_event_set_busy()` 按 epoch 使排队旧输入失效；深睡请求优先并使更早输入失效；`app_event_cancel_sleep()` 只清标志、保留队列 | 电子纸刷新 1–2 s，避免刷新期间双击/排队输入在下一页重放，以及长按 AI 打开 POWER 菜单后误执行旧点击 |
| `sticky_hal/devices/sticky_touch.{h,cpp}` | 滑动改为原始方向 `SwipeLeft` / `SwipeRight`；新增 Tap（按下点坐标，单轴漂移 `< 24 px`）；保留 `sticky_touch_get_last_tap()` 兼容接口 | 滑动方向由 `modules/ui/ui_geometry.cpp` 按当前版式映射；Tap 取按下点，避免松手前手指滚动误触邻行 |
| `sticky_hal/devices/sticky_buzzer.{h,cpp}` | 在 `sticky_buzzer_beep()`（2400 Hz / 60 ms）外新增 `sticky_buzzer_tap()`（3000 Hz / 16 ms）与 `sticky_buzzer_key()`（2000 Hz / 28 ms）；去掉已弃用的 `ledc_channel_config_t::intr_type` 赋值 | 供 `modules/sound/sound.cpp` 按 SOUND 开关统一调用；ESP-IDF v6.0 起 LEDC 中断由驱动内部处理（上游按 v5.4 编写），同步上游时保留删除 |
| `sticky_hal/devices/sticky_rtc.{h,cpp}` | 新增 `sticky_rtc_set_time()`：按 PCF8563 0x02..0x08 写 UTC（BCD、清 VL、读回校验） | 供 SNTP 同步回调使用；自研应用层不再调用 `sticky_rtc_initialize_time()` 的 demo epoch 逻辑 |
| `sticky_hal/devices/sticky_power.{h,cpp}` | 新增 `sticky_power_power_off()`：等 AI 松开 → 关外设轨 → 置 0 `PWR_HOLD` / `PWR_LOCK` → 配 AI 低电平唤醒后进入深睡；`sticky_power_log_wakeup_reason()` 改用 `esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT1)` | 实现电池供电下的真关机；原 `sticky_power_enter_deep_sleep()` 保持锁存，仅深睡；ESP-IDF v6.0 起 `esp_sleep_get_wakeup_cause()` 弃用（只返回单个唤醒源），同步上游时保留新 API |
| `sticky_hal/board/board.cpp` | `esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_UNDEFINED` 改为 `(esp_sleep_get_wakeup_causes() & ~BIT(ESP_SLEEP_WAKEUP_UNDEFINED)) != 0`，并显式 `#include "esp_bit_defs.h"` | ESP-IDF v6.0 起 `esp_sleep_get_wakeup_cause()` 弃用；注意非深睡启动时新 API 返回 `BIT(ESP_SLEEP_WAKEUP_UNDEFINED)`（非 0），不能直接判 `!= 0` |

## 同步上游

```bash
git clone --depth 1 https://github.com/Seeed-Projects/OSHW-reTerminal-Sticky /tmp/OSHW-reTerminal-Sticky

# 逐组件比对，例如：
diff -ru /tmp/OSHW-reTerminal-Sticky/examples/esp-idf/components/seeed_epaper components/seeed_epaper
diff -ru /tmp/OSHW-reTerminal-Sticky/examples/esp-idf/dashboard/main components/sticky_hal
```

上游 demo 验证于 ESP-IDF v5.4，本项目使用 v6.1.1；遇到编译或 API 差异时优先检查版本差异。同步后至少重新运行 `tests/host/run_tests.sh` 与 `idf.py build`，并核对 `AppEventTap`、`app_event_wait(..., &tap)` 等调用点。
