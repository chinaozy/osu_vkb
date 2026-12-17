# osu_vkb

为 **osu! std** 模式特化的超低延迟触控屏虚拟双键键盘系统，包含 **Linux `/dev/uinput` 接收端（Rust 单一二进制）**、**内嵌 Web 输入端** 与 **Android 原生输入端（Kotlin + C++17 NDK）**。

## 核心特性

- **osu! std 全屏交替特化**：
  - 全屏 100% 为有效触控区，无需划分左右按键区域。
  - **单指点击**：严格按 `Z → X → Z → X` 交替触发。
  - **双指叠加**：按住一指保持当前键不松，第二指按下同时触发另一键。
  - **防误触与防卡键**：严格忽略第 3 指及以上触点；默认零软件防抖（支持在设置抽屉按需开启）；切后台/失焦/断连自动释放全部按键；UDP 模式内置 `udp-watchdog` 且仅接管 UDP 自身按下的按键，不干扰 TCP/USB 长按。
- **统一 12 字节二进制协议**：全量 `state_mask` 状态同步，UDP 丢包自愈，支持 `PING/PONG` 微秒级 RTT 监测（详见 [docs/protocol.md](docs/protocol.md)）。
- **五路低延迟接入**：
  1. **Root USB HID 硬件键盘（免 PC 接收端）**：在已 Root 的 Android 设备上通过 ConfigFS 注册标准 USB HID Boot Keyboard（`/dev/hidg0`），由原生高优先级 `hid_helper` 进程直写 8 字节 HID 键盘报告，插上任意主机（Linux / Windows / macOS）即插即用，支持自定义 K1/K2 键位；切换期间自动屏蔽 USB AOA 抢占并支持安全热拔插。
  2. **原生 USB AOA（接收端最高优先级）**：Linux 端通过 `nusb` 直连手机 Bulk IN/OUT（无需 `adb reverse`），Android 端（非 Root HID 模式下）自动切换并锁定，断开后自动回滚至手动模式。实测往返 RTT 低至 `~0.2 ms`。
  3. **有线 ADB TCP**：`TCP_NODELAY` + `IPTOS_LOWDELAY`（默认端口 `29290`）。
  4. **无线局域网 UDP**：`IPTOS_LOWDELAY` + 序列号乱序过滤（默认端口 `29291`）。
  5. **内嵌 Web 输入端**：接收端自带 HTTP + 二进制 WebSocket 服务（默认端口 `29292`），浏览器即开即用。
- **极致 Android 原生管线**：开启 `requestUnbufferedDispatch` 绕过 VSync 触摸批处理，C++ 无锁 SPSC 队列 + `eventfd` + 高优先级发送线程（`PRIO_PROCESS=-16`），热路径零对象分配。

---

## 快速开始

### 1. Linux 接收端权限与启动

下载 Release 中的 `osu-vkb-receiver-linux-x86_64`、`99-osu-vkb.rules` 和 `setup-udev.sh`：

```bash
# 赋予 /dev/uinput 与 Android USB AOA 设备用户态访问权限
sudo ./setup-udev.sh

# 启动接收端（默认映射 KEY_Z / KEY_X；支持 USB AOA 自动切换）
./osu-vkb-receiver-linux-x86_64 --verbose --usb-aoa-auto-switch
```

常用参数：`--k1 Z --k2 X`、`--tcp-port 29290`、`--udp-port 29291`、`--web-port 29292`、`--no-usb-aoa`。

### 2. 输入端连接方式

- **Android 原生 App（推荐）**：安装 Release 中的 `osu-vkb-android-release.apk`。
  - **Root HID（免接收端，需 Root）**：打开设置抽屉选择 `Root HID` 并授予 Root 权限，即可将手机直接模拟为 USB HID 键盘（可在设置中自定义 K1/K2，如 `Z` / `X`），无需在电脑运行接收端。
  - **USB AOA（最推荐，免 Root）**：插上数据线并运行 `--usb-aoa-auto-switch`，手机授权弹窗确认后即自动切换直连。
  - **有线 ADB TCP**：在电脑执行 `./adb-connect.sh` 后，App 默认即可连接 `127.0.0.1:29290`。
  - **无线 LAN UDP**：长按 App 右上角齿轮 0.6 秒（或按音量键）打开设置抽屉，切换 `LAN UDP` 并填入电脑局域网 IP（端口 `29291`）。TCP 与 UDP 的 IP/端口独立保存。
- **Web 浏览器输入端**：手机（或有线 `./adb-connect.sh` 后本机）访问 `http://<电脑IP>:29292`。

---

## 从源码构建

```bash
# 1. 构建并测试 Linux 接收端
cd receiver && cargo test && cargo build --release

# 2. 运行 C++ 状态机宿主机测试
g++ -std=c++17 -O2 -Wall -Wextra -Iandroid/app/src/main/cpp \
  android/app/src/main/cpp/tests/test_state_machine.cpp -o /tmp/test_osu_cpp && /tmp/test_osu_cpp

# 3. 构建 Android Release APK（需要 Android SDK 与 NDK 28.2）
cd android && ./gradlew assembleRelease
```

---

## 项目结构

```text
osu_vkb/
├── docs/protocol.md   # 12B 二进制协议与状态机规范
├── receiver/          # Linux 接收端（Rust uinput + TCP/UDP/WS/USB-AOA）
├── web/               # 内嵌 Web 输入端（HTML/CSS/JS）
├── android/           # Android 原生输入端（Kotlin + JNI/NDK C++17）
└── scripts/           # udev 权限规则与 adb reverse 辅助脚本
```
