# ESP-Mosaico `agy_monitor` — Google Antigravity CLI 状态同步显示器

在 ESP-Mosaico 480×480 屏幕上以**黑底白字**高对比仪表盘实时显示 Mac 上 Google Antigravity CLI (`agy`) 的状态，支持 **USB 有线优先 + 脱离 USB 自动切换 Wi-Fi 同步**，并在屏幕顶部右上角与底部同步栏显示当前传输链路指示：

- **顶部链路指示徽章**：
  - **`USB`**（白底黑字实心胶囊）：已连接 USB，优先通过 ESP-Iris 有线高速同步
  - **`WiFi`**（黑底白框胶囊）：已脱离 USB，自动切换为局域网 Wi-Fi 同步
  - **`--`**（灰字暗框胶囊）：当前离线 / 等待 Mac 伴侣脚本响应
- **同步当前时间**：下发 Mac 本机本地时间（`HH:MM:SS` + `MM-DD 周X`），设备端每秒顺滑走时；低功耗或降亮状态下自动切换 `HH:MM` 以减少屏幕刷新
- **剩余使用量与周余量重置倒计时**：显示 5H 主配额百分比、重置倒计时、周余量百分比以及实时走时的**周余量重置倒计时**（如 `6d 22h 55m`）
- **当前 Model 与使用状态**：模型名、Agent 状态（`RUNNING` / `THINKING` / `IDLE` / `WAITING` / `ERROR` / `OFFLINE`）、上下文占用率、活跃会话数与当前工作区
- **屏幕亮度调节**：点击底部 **「亮度 XX%」** 打开设置浮层，支持滑动条无级调节（`10%–100%`）及快捷挡位（`-10%` / `暗 25%` / `中 60%` / `+10%`），也可通过**双击 AI 键**循环切换亮度（`25% → 50% → 75% → 100%`），设置自动保存至 NVS
- **电池续航与功耗管控**：
  - 实时读取 BQ27220 电量计显示电池百分比、充放电状态、电流与预计剩余续航，并在空闲时自动降低屏幕亮度或进入 AMOLED Sleep-In 息屏（轻触屏幕或按 AI 键唤醒）
  - 三档功耗模式：**智能省电**（电池 30s 降亮 / 90s 息屏，30s 同步）、**极致续航**（15s 降亮 / 45s 息屏，60s 同步）、**常亮性能**（保持常亮，仅极低电量 <5% 时保护息屏）
  - 启用 Wi-Fi Modem Sleep（息屏时关闭 Wi-Fi 射频，唤醒后自动重连并同步）、自动降亮与 AMOLED Sleep-In 息屏、关闭闲置 Codec 电源轨与状态 LED
- **自动更新 + 手动刷新**：默认每 **10 秒** 自动同步（电池省电模式自适应拉长周期）；点击屏幕左下角 **「手动刷新」** 或短按机身 **AI 键（GPIO7）** 立即秒刷，**长按 AI 键**立即息屏省电

---

## 1. 编译与烧录到 ESP-Mosaico

在 ESP-Mosaico 工作区根目录下执行：

```bash
# 编译固件与 GSP UI 包
python3 mosaico.py project build --project projects/agy_monitor

# 通过 USB (ESP-Iris) 烧录到设备
python3 mosaico.py iris system-update --project projects/agy_monitor
```

如需在本地用模拟器预览：

```bash
python3 mosaico.py project sim --project projects/agy_monitor --interactive
```

---

## 2. 配置 Wi-Fi（脱离 USB 时自动切换用）

设备会直接读取 **Vibe Mode 共享 Wi-Fi 凭据**（无需单独写死在代码里）：

- 在设备开机按住 AI 键进入 Vibe Mode 的设置页面连上一次 Wi-Fi，或通过命令行配置（密码在交互提示中输入）：
  ```bash
  python3 mosaico.py iris test recovery-wifi --project projects/agy_monitor --ssid "<你的WiFi名称>"
  ```
- 插上 USB 同步过一次后，设备会自动记住 Mac 的局域网地址并存入 NVS；即使直接开机在 Wi-Fi 下使用，也会通过 UDP `18766` 端口自动发现同局域网的 Mac 伴侣脚本。

---

## 3. 配置 Antigravity CLI (`agy`) 实时状态桥接

进入一次 `agy` TUI 对话，执行官方 `/statusline` 命令挂载桥接脚本：

```text
/statusline <你的本地路径>/projects/agy_monitor/tools/mac_sync/agy_statusline_bridge.py
```

`agy` 会在每次模型/上下文/状态/配额变化时通过官方 JSON hook 写入 `~/.cache/agy-mosaico/status.json`，同时保留终端底部状态栏显示。

---

## 4. 启动 Mac 同步守护脚本（同时托管 USB + Wi-Fi）

直接运行即可同时开启 USB 同步与局域网 Wi-Fi HTTP/UDP 服务：

```bash
python3 projects/agy_monitor/tools/mac_sync/agy_mosaico_sync.py
```

常用参数：

- `--interval 10`：设置自动同步周期（秒，默认 `10`）
- `--wifi-only`：仅开启 Wi-Fi 局域网同步服务（不轮询 USB）
- `--usb-only`：仅开启 USB 同步（不监听 HTTP/UDP 端口）
- `--demo`：提供一组演示数据，快速验证界面与双模切换
- `--inspect`：查看 `~/.cache/agy-mosaico/status.json` 原始与归一化内容
- `--dry-run`：仅打印下发 JSON，不连接硬件或开启端口

---
