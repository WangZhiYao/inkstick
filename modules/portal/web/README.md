# modules/portal/web — portal 网页模板

手机端 captive portal 页面的源码（单一事实来源）。固件没有文件系统分区：页面在构建时由
`EMBED_TXTFILES` 嵌入 `.rodata`，由 `portal_page.h` / `time_portal_page.h` 的 `std::string_view`
访问器交给 HTTP 适配器，再替换占位符发送；运行时不读文件，也不依赖 SD/文件系统。

| 页面 | 模板 | 访问器 | 占位符 | HTTP 适配器 | JS 测试 |
| --- | --- | --- | --- | --- | --- |
| WiFi 配网 | `portal.html` | `portal_page.h`（`portalPageHtml()`） | `{{AP_SSID}}`、`{{AP_PASSWORD}}`、`{{PORTAL_URL}}` | `portal_http.cpp` | `tests/host/portal_js_test.mjs` |
| TIME 设置 | `time_portal.html` | `time_portal_page.h`（`timePortalPageHtml()`） | 上述 3 个 + `{{OFFSET_VALUE}}`、`{{OFFSET_LABEL}}`、`{{OFFSET_OPTIONS}}`、`{{REFRESH_VALUE}}`、`{{REFRESH_LABEL}}`、`{{REFRESH_OPTIONS}}`、`{{NTP1}}`、`{{NTP2}}` | `portal_http.cpp` | `tests/host/time_portal_js_test.mjs` |

## 规则

- **页面自包含**：CSS/JS 内联，不引外部字体、脚本或图片——手机连的是没有互联网的 SoftAP。
  页面只允许同源 `fetch`（WiFi 页：`/status`、`/scan`、`/connect`；TIME 页：`/time/status`、`/time/save`）。
- **统一 setup portal**：`portal_http.cpp` 同时提供 `portal.html`（WiFi tab）与
  `time_portal.html`（TIME tab），两个页面顶部都有 `/wifi` / `/time` 链接。根路径 `/`
  按启动入口的 `default_time_tab` 返回对应页面；TIME 入口默认落到 TIME，WiFi 入口默认落到 WIFI。
- **占位符契约**：HTML 保留 `{{NAME}}`，由适配器 `replaceAll` + `htmlEscape`/选项构造替换；
  改占位符必须同步适配器与 JS 测试。测试直接读取本目录 `.html`（不再从 C++ 头文件抠字符串）。
- **下拉菜单**：TIME 页的时区/刷新间隔使用自定义 `.pick`（按钮 + 列表 + 隐藏 input），
  不用原生 `<select>`，避免手机系统弹出白底/蓝色高亮菜单；选项由适配器生成 `.pick-item`
  按钮（带 `data-value`/`aria-selected`），选中后写回隐藏 input 并更新标签。
- **不要再内联回 C++**：新增页面放 `modules/portal/web/<name>.html`，文件名保持唯一（IDF 用 basename
  生成 linker symbol）；在 `modules/portal/CMakeLists.txt` 加 `EMBED_TXTFILES`，提供访问器并更新适配器、
  JS 测试、文档。
- **安全**：页面/脚本不得记录密码（`console`/storage/cookie 均禁止）；AP 密码只用
  `{{AP_PASSWORD}}` 占位符注入；SSID/密码保留原始字节（不 trim），仅做 URL 编码。
- 改完跑 `./tests/host/run_tests.sh`（JS 状态机 + 占位符/安全断言）与 `idf.py build`；
  没有真机日志时按 `ARCHITECTURE_STANDARDS.md` IN-17 明确标注未验证项。
- 视觉规则见 [DESIGN.md](../../../DESIGN.md)（黑底白字、无圆角、无衬线大标题）；行为/错误/时序见
  [INTERACTION.md](../../../INTERACTION.md) §4.7 与 TIME SETUP 章节。
