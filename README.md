# Silver Palace DualSense Bridge

非官方的《白银之城》PC 版 DualSense / DualSense Edge 原生输入代理：直接读取手柄 HID，并在游戏进程内接管 XInput。无需 DS4Windows、ViGEmBus 或 Steam Input，不额外常驻进程。

> 本项目与 Elementa、Happy Elements、Sony、Microsoft 均无关联。第三方 DLL 注入/代理可能触发反作弊检测并影响账号，使用风险自负。详见[风险与限制](#风险与限制)。

## 测试环境

- 2026 年 12 月国服官方启动器版本 `1.2.8.2416`
- DualSense 通过 USB 连接（Windows 11）
- 实测功能：PS5 按键图标、摇杆、按键、扳机、触摸板压按（映射为 Xbox View）、基础震动
- 蓝牙输入解析已实现，但未在蓝牙连接下完成实测
- 游戏更新后延迟导入表或内部布局可能变化，届时需要重新适配

## 功能

- 通过 Windows HID 直接读取 DualSense（`VID_054C`、`PID_0CE6`）和 DualSense Edge（`PID_0DF2`）
- 摇杆、十字键、面键、肩键、扳机、L3/R3、Options、Create/Share、PS 读取
- 触摸板压按映射为 Xbox `View`（游戏内对应触摸板图标的功能，例如对话自动播放/探索地图）
- `XInputSetState` 震动转为 DualSense 普通马达震动
- 固定显示 PS5 按键图标，并在游戏退出重写配置后自动保留该设置（本代理通过 `SP.KeyIcon.ForceDeviceSet=2` 固定图标；游戏本身支持图标切换，但代理没有实现自动跟随输入设备切换）
- 没有额外驱动、后台服务或常驻程序

### 未实现

- 自适应扳机阻力
- DualSense 高级触觉反馈（音圈/音频驱动触觉）
- 其他手柄映射、按键重绑定 GUI

## 构建

需要 Windows 10/11 x64 和 Visual Studio 的 MSVC 生成工具（C++ 桌面开发）：

1. 打开 **x64 Native Tools Command Prompt for VS**
2. 进入仓库目录，运行：

```bat
build.bat
```

产物：

- `dist\dsound.dll`：代理 DLL
- `dist\test_xinput.exe`：独立 XInput 测试程序

> 分发的只有自行编译的代理 DLL；不要把 `C:\Windows\System32\dsound.dll`、游戏文件或 `dsound_orig.dll` 提交到仓库。

## 安装

安装前请先关闭《白银之城》和官方启动器。代理 DLL 有两种获取方式。

### 方式一：直接下载 Release（推荐，无需自己编译）

1. 打开 [Releases](https://github.com/LittleEtx/silverpalace-dualsense-bridge/releases/latest)，下载 `dsound.dll` 和 `SHA256SUMS.txt`
2. 可选：核对下载文件的 SHA-256：

```powershell
Get-FileHash -Algorithm SHA256 .\dsound.dll
```

3. 将下载的 `dsound.dll` 放到任意位置，例如 `%USERPROFILE%\Downloads\dsound.dll`
4. 获取本仓库（`git clone` 或下载 Source code ZIP）后，在**管理员 PowerShell** 中运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\install.ps1 -DllPath "$env:USERPROFILE\Downloads\dsound.dll"
```

### 方式二：从源码构建后安装

1. 先按上一节运行 `build.bat`，得到 `dist\dsound.dll`
2. 在**管理员 PowerShell** 中运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\install.ps1
```

如果游戏不在默认路径，两种方式都可以追加 `-GameRoot`：

```powershell
.\scripts\install.ps1 -DllPath "$env:USERPROFILE\Downloads\dsound.dll" -GameRoot "C:\Program Files\SilverPalaceLauncherCN\Silver Palace"
```

### 手动安装

如果不运行安装脚本，可以手动完成：

1. 将 `dsound.dll` 放到 `<GameRoot>\SilverPalace\Binaries\Win64\dsound.dll`
2. 将 `C:\Windows\System32\dsound.dll` 复制为 `<GameRoot>\SilverPalace\Binaries\Win64\dsound_orig.dll`
3. 在 `<GameRoot>\SilverPalace\Saved\Config\WindowsClient\Engine.ini` 中加入：

   ```ini
   [ConsoleVariables]
   SP.KeyIcon.ForceDeviceSet=2
   ```

4. 从官方快捷方式启动游戏

安装脚本会：

- 备份已有 `dsound.dll`、`dsound_orig.dll` 和 `Engine.ini` 到 `%LOCALAPPDATA%\SilverPalaceDualSense\backup-*`
- 将代理 DLL 放到 `SilverPalace\Binaries\Win64\dsound.dll`
- 把系统 `dsound.dll` 复制为同目录的 `dsound_orig.dll`，供代理转发所有 DirectSound 导出
- 在 `Engine.ini` 中确保：

```ini
[ConsoleVariables]
SP.KeyIcon.ForceDeviceSet=2
```

然后通过原始官方快捷方式启动游戏即可。

调试日志：`%TEMP%\SilverPalaceDualSense.log`。

## 卸载

关闭游戏后，在管理员 PowerShell 中运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\uninstall.ps1
```

脚本会删除代理 DLL 和 `dsound_orig.dll`，移除 `Engine.ini` 里的 `SP.KeyIcon.ForceDeviceSet=2` 设置。备份目录不会自动删除。

## 独立测试

在包含 `dsound.dll`、`dsound_orig.dll` 和 `test_xinput.exe` 的目录内运行：

```powershell
.\test_xinput.exe 10
```

`connected=1` 且 `packet` 随 HID 输入递增，说明代理 DLL 已加载、XInput 接管成功、DualSense 读取正常。

> 测试时请确保 DS4Windows、Steam Input 或其他会读取/接管手柄的软件没有占用手柄。

## 工作原理

1. 游戏会加载 `SilverPalace\Binaries\Win64\dsound.dll`；仓库的代理 DLL 利用这个加载点先于输入初始化进入游戏进程。
2. 代理把全部 DirectSound 导出转发给同目录的系统 `dsound_orig.dll`，音频调用保持正常。
3. 代理解析主程序的**普通导入表与延迟导入表**，把 `XInputGetState`（序号 2）与 `XInputSetState`（序号 3）替换为自己的实现。当前游戏版本把 XInput 放在延迟导入表中。
4. 后台线程枚举 DualSense HID 设备、读取输入报告，按 DS5 协议解析后转换为 `XINPUT_GAMEPAD`；触摸板压按或 Create/Share 都映射到 `XINPUT_GAMEPAD_BACK`（View）。
5. 拔出手柄或 `ReadFile` 失败时清空连接状态并尝试重新枚举，支持热插拔。
6. 游戏退出时会重写 `Engine.ini`。代理在 `DLL_PROCESS_DETACH` 阶段补写 `[ConsoleVariables] SP.KeyIcon.ForceDeviceSet=2`，让下一次仍使用 PS5 图标。
7. 日志写入 `%TEMP%\SilverPalaceDualSense.log`，仅用于排查加载/hook/连接问题，无遥测、无联网行为。

## 风险与限制

- **反作弊**：本项目在游戏进程内修改导入地址表（IAT）并加载未签名 DLL，这属于第三方修改。即使只处理手柄输入，也可能被反作弊警告、拦截或导致账号处罚。作者不对账号安全作任何保证。
- **游戏更新**：导入表、XInput 调用方式或配置行为变化后可能失效，甚至导致无法启动。出现异常时请运行卸载脚本。
- **其他手柄**：只处理 DualSense/Edge，并且只使用 0 号 XInput 槽位。当前游戏版本通过延迟导入加载 XInput，其他槽位不会被转发到系统 XInput；多手柄场景未支持。
- **高级反馈**：本实现只映射了普通震动马达，没有自适应扳机和完整触觉反馈。
- **输入聚焦**：`XInputGetState` 只按槽位返回手柄状态，没有实现窗口是否拥有焦点的判断。
- **代码签名**：DLL 未签名，部分安全软件可能拦截或隔离它。只从本仓库源码构建，不要下载来源不明的二进制。

## 许可

[MIT](LICENSE)

协议解析参考了公开的 DualSense HID 报告格式与 DS4Windows 项目的公开实现思路（未复制其代码）。`dsound.dll` 代理加载、XInput hook 和配置持久化逻辑为本项目独立实现。
