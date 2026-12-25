# NVGuard

NVGuard 是给轻薄独显笔记本用的一个小型 Windows 服务，用来把显卡的核心与显存频率限制在设定范围内，并关闭 NVIDIA 会自动抬高功耗或频率的几套机制。它服务于一个很具体的日常场景：用中等画质长时间玩《原神》时，希望帧率和功耗都稳定在预期之内，温度相对低一些，不因为短时加速让机器忽快忽慢、温度冲高。

它不追求把显卡榨到极限，只希望这张卡按照一个温和、可重复的状态工作。默认把核心锁在 300–1245 MHz、显存锁在 0–5501 MHz，需要调整时改配置文件即可。

## 测试机型

已在 ThinkBook 16 G4+ IAP（21CY，i5-12500H，RTX 2050，BIOS HYCN54WW，NVIDIA 驱动 596.36）上测试通过。其他机型的设备路径、驱动行为和可用频率范围可能不同，使用前请先确认配置范围。

## 守护内容

正常情况下频率守护每 5 秒执行一次，Platform Boost、AutoFL 与 Dynamic Boost（NPCF）每 60 秒（1 分钟）执行一次。任一项失败时只推迟该项的下一次执行：从该项的基础间隔开始按连续失败次数翻倍，上限 60 秒，成功后恢复正常节拍；因此四项均正常时仍保持 5 秒/60 秒轮询。配置变化时 Platform Boost、AutoFL 与 Dynamic Boost 会立即执行一次，睡眠恢复时各守护全部立即重新执行，两者都会清零失败退避。服务进程以空闲（Idle）优先级运行。

- 频率：通过 NVML 锁定核心与显存频率，并回读确认实际值落在配置范围附近；外部重置后下一轮（最多 5 秒）重新施加。
- Platform Boost：只对 base profile 读写单条 DRS 设置 `0x10834FFE`，目标为 Disabled；不枚举或批量改写 profile。
- AutoFL（nvtopps 插件）：只在服务已有的 `_nvtopps` 键中写入 `DisableLoad=1` 并检查 `NVDisplay.Container.exe` 是否仍加载 `_nvtopps.dll`；服务键不存在时视为插件未安装，不创建注册表键。插件仍加载时报告 `PENDING`，直到容器重启后确认插件未加载。
- Dynamic Boost（NPCF）：禁用 `ACPI\NVDA0820\NPCF` 设备，确认禁用后用 `DIF_REMOVE` 删除设备节点，使其不在设备管理器默认列表中出现；Windows 重新枚举该设备后，下一轮（最多约 1 分钟）会再次处理。
- 日志：默认不写日志文件，避免频繁写盘。需要排查问题时在配置里设 `[log] enabled=1`；`--once` 与 `--console` 始终输出到控制台。
- 工作集：每 60 秒调用一次 `SetProcessWorkingSetSize` 回收自身工作集，降低常驻内存。

## 安装与卸载

在仓库根目录先编译：

```bash
make
```

如果系统里只有 `mingw32-make`，就用 `mingw32-make`。然后以管理员身份运行安装脚本：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\install.ps1
```

安装脚本会创建 `C:\ProgramData\NVGuard`，重置目录所有权为 Administrators、去掉继承 ACE 并只允许 SYSTEM 与 Administrators 完全控制、Users 只读执行（拒绝经重解析点安装）。脚本只接管镜像路径精确指向该目录可执行文件的同名服务，复制文件并写入 install.marker，注册并启动服务 `NVGuard`（显示名 `NVGuard GPU Guard`，Automatic，LocalSystem），并设置失败重启。首次启动且配置文件不存在时，服务会生成默认配置。

卸载服务：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\install.ps1 -Uninstall
```

卸载先验证安装目录所有者为 Administrators 或 SYSTEM、目录与可执行文件不是重解析点、install.marker 内容正确，且同名服务的镜像路径仍指向该目录；验证通过后才停止并删除 `NVGuard` 服务与可执行文件。旧版本缺少标记，需先用当前版本安装一次；验证失败时不停止服务、不删文件。配置文件和日志保留在 `C:\ProgramData\NVGuard`。

## 配置

配置文件位于 `C:\ProgramData\NVGuard\NVGuard.ini`，服务每 5 秒读取一次，修改后约 5 秒内生效，无需重启服务。目录 ACL 只允许管理员写入，修改配置需要管理员权限。

```ini
[clocks]
gpu_min_mhz=300
gpu_max_mhz=1245
mem_min_mhz=0
mem_max_mhz=5501

[boost]
disable_platform_boost=1
disable_nvtopps=1
disable_npcf=1

[log]
enabled=0
```

- `[clocks]`：核心与显存的锁定下限和上限，单位 MHz。核心可用范围 210–2100 MHz；显存上限必须是显卡支持的显存频率（7001、5501、810、405），`mem_min_mhz=0` 表示不设下限。
- `[boost]`：三个开关取 `1` 启用对应守护，取 `0` 只停止守护、不主动还原已经做出的改动。
- `[log]`：`enabled=0` 默认关闭文件日志；设为 `1` 后写入 `C:\ProgramData\NVGuard\NVGuard.log`，超过 2 MB 轮转为 `NVGuard.log.old`。轮转或改名失败时暂停写日志，不在原文件上继续追加。
- 值都填十进制整数；缺少或重复必需键、出现超出范围或格式错误的值时，整份配置视为无效，继续使用上一次有效配置，`--once` 会返回 1。服务运行中配置文件被删除时会重新生成并载入默认配置。

恢复 Dynamic Boost：把 `disable_npcf` 改为 `0`，再以管理员运行 `pnputil /scan-devices` 让设备重新枚举。恢复 AutoFL：把 `disable_nvtopps` 改为 `0`，删除 `_nvtopps` 下的 `DisableLoad` 值或将其设为 `0`，再重启 `NVDisplay.ContainerLocalSystem`。`disable_platform_boost=0` 只是不再写该设置。卸载脚本只停服务和删除文件，不自动还原这些系统设置。

## 运行模式

- `NVGuard.exe --once`：立即执行一轮并退出；配置有效且全部守护成功返回 0，配置无效或 AutoFL 插件仍加载返回 1。需要管理员权限。
- `NVGuard.exe --console`：前台循环，同时向控制台输出。需要管理员权限。
- 无参数：作为服务运行，由服务控制管理器启动。
- 未知参数打印用法并返回 2。停止服务时在守护步骤之间响应停止事件并推进 `CheckPoint`；单个阻塞中的驱动调用仍需返回后才会退出。

服务控制：`sc.exe stop NVGuard`、`sc.exe start NVGuard`、`sc.exe query NVGuard`。

## 代码结构

- `NVGuard/src/daemon.c`：服务生命周期、配置重载与各守护的调度、`wmain`。
- `NVGuard/src/config.c`、`NVGuard/src/config.h`：配置模型、默认值、解析与范围校验。
- `NVGuard/src/clocks.c`：NVML 加载、硬件范围查询、锁频与回读校验。
- `NVGuard/src/platform_boost.c`：NVAPI DRS 单条 Platform Boost 设置。
- `NVGuard/src/power_guards.c`：nvtopps/AutoFL 与 NPCF/Dynamic Boost 守护。
- `NVGuard/src/log.c`、`NVGuard/src/log.h`：日志打开、按需写入、运行中轮转与输出。
- `NVGuard/src/guards.h`：守护接口声明；`NVGuard/src/winutil.h`：从 System32 加载驱动 DLL。
- 根目录 `Makefile`：编译入口；`scripts/install.ps1`：服务安装与卸载。

## 构建

在仓库根目录运行：

```bash
make
```

`make` 编译 `NVGuard/src/*.c` 并链接为 `NVGuard/build/NVGuard.exe`，目标文件放在 `NVGuard/build/obj/`；`make clean` 删除目标文件与构建产物。如果系统里只有 `mingw32-make`，就直接用它。编译选项为 `-std=c11 -O2 -Wall -Wextra -Werror -DUNICODE -D_UNICODE -municode -static`，链接 `-ladvapi32 -lcfgmgr32 -lsetupapi`。

## 已知限制

- AutoFL 的 `DisableLoad=1` 在 NVDisplay 容器下次启动时生效；插件仍加载时服务会报告 `PENDING`，需要重启 `NVDisplay.ContainerLocalSystem` 后才会转为正常。
- NPCF 设备被 Windows 重新枚举后会短暂出现，服务在下一轮（最多约 1 分钟）再次禁用并移除。

## 许可证与商标

本项目采用 MIT 许可证，详见 [LICENSE](LICENSE)。

文中提及的 NVIDIA、GeForce、RTX、Dynamic Boost、Lenovo、ThinkBook、Windows、《原神》等名称、标识与商标归各自权利人所有；其他商标归相应厂家所有，本项目与上述厂商无关。
