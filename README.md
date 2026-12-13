<div align="center">

# Intel-GPU-VRAM-Keepalive

Prevents Windows from evicting a loaded LLM's weights out of an idle Intel Arc dGPU's VRAM — for headless GPUs. A no-op GPU kernel heartbeat resets the driver's idle timer. Double-click to run; no oneAPI install needed.

[![English](https://img.shields.io/badge/%F0%9F%87%BA%F0%9F%87%B8%20English-2f81f7?style=for-the-badge)](#english)
[![简体中文](https://img.shields.io/badge/%F0%9F%87%A8%F0%9F%87%B3%20%E7%AE%80%E4%BD%93%E4%B8%AD%E6%96%87-de2910?style=for-the-badge)](#chinese)

</div>

<a id="english"></a>

## Download

Grab **`gpu-keepalive-win64.zip`** from the [latest Release](../../releases/latest), unzip it, and double-click `keep-vram-alive.cmd`.

The program finds the discrete GPU by itself — **no Intel oneAPI installation required** (the runtimes ship inside the zip).

## Build from source

This repo is the complete source. You need the [Intel oneAPI Base Toolkit](https://www.intel.com/content/www/us/en/developer/tools/oneapi/base-toolkit.html) (DPC++/C++ compiler + SYCL):

```
build.cmd
```

Or manually:

```
icx -fsycl /EHsc -O2 keepalive.cpp -o gpu-keepalive.exe
```

The compiled `gpu-keepalive.exe` depends on a few Intel runtime DLLs (`sycl9.dll` etc.) from your local oneAPI installation; when distributing it, package it the same way as the Release zip.

| File | Description |
| --- | --- |
| `keepalive.cpp` | The entire source (single file) |
| `keep-vram-alive.cmd` | Launcher script |
| `build.cmd` | One-click build |
| `LICENSE` | MIT |

## What it fixes

Windows' display driver **demotes** a GPU's resident memory after the card sees no GPU submissions for a while.

Measured on a headless Intel Arc Pro B70: an 8 GiB allocation **completely disappears after ~90 s of idle**.

This is fatal for local LLMs — the engine still thinks the model is "loaded", but the weights have actually been moved to system RAM and then into the page file. The next request has to re-upload everything. One reported measurement: prompt processing drops from 174 tok/s to 1.9 tok/s.

Tested with a real 35B MoE model (no requests, pure idle):

| Idle time | Engine VRAM usage |
| --- | --- |
| 2 s | 26,588 MiB |
| 65 s | 15,725 MiB |
| 99 s | 3,949 MiB |
| 193 s | **0 MiB** |

The process stays alive and responsive the whole time — **only the VRAM disappears**.

## How it works

`gpu-keepalive.exe` submits a **do-nothing GPU kernel** at a fixed interval. The submission itself counts as GPU activity, so the driver's idle timer keeps resetting and the VRAM is never reclaimed. The kernel does no computation, so it doesn't interfere with anything else running on the card.

Controlled test with the same 8 GiB allocation:

| | Result |
| --- | --- |
| Without the tool | 8267.8 MiB → **0 MiB** (0% retained) |
| With the tool | 8267.8 MiB → **8267.8 MiB** (100% retained) |

**Default interval: 30 s.** The eviction trigger was measured at roughly 45–60 s (varies with memory pressure); 30 s leaves clear headroom.

Overhead: ~85 MB resident RAM; a few seconds of cumulative CPU over tens of minutes.

## Usage

**Just double-click `keep-vram-alive.cmd`** — it auto-detects the discrete GPU and keeps its VRAM resident.

For finer control, run it from a command line:

```
keep-vram-alive.cmd                      auto-detect, lock the discrete GPU
keep-vram-alive.cmd --list               list found GPUs and which ones will be locked
keep-vram-alive.cmd --watch-process NAME only run while the named process is running
keep-vram-alive.cmd --name "B580"        lock only GPUs whose name contains B580
keep-vram-alive.cmd --index 1            lock only GPU #1
keep-vram-alive.cmd --all-gpus           lock every GPU (including iGPUs)
keep-vram-alive.cmd --interval-ms 10000  change the submission interval (default 30000 = 30 s)
```

### Recommended: `--watch-process`

It makes the tool **submit kernels only while the named process is running**, so the GPU isn't touched while no model is loaded:

```
keep-vram-alive.cmd --watch-process llama-server
keep-vram-alive.cmd --watch-process xestrata-engine
```

(Write the process name, without `.exe`.)

### Check the verdict with `--list`

```
[0] Intel(R) Arc(TM) Pro B70 Graphics   (level_zero)  [discrete - will be kept]
[1] Intel(R) Arc(TM) Graphics           (level_zero)  [integrated - skipped]
[2] Intel(R) Arc(TM) Graphics           (opencl)      [integrated - skipped]
[3] Intel(R) Arc(TM) Pro B70 Graphics   (opencl)      [discrete - will be kept]
```

Each physical card appears twice (once via OpenCL, once via Level Zero). The tool creates **one submission queue per physical GPU**, so there's no double work.

## How the discrete GPU is identified

**Not by VRAM size.** On this machine:

| GPU | Reported global_mem_size | Reality |
| --- | --- | --- |
| Arc Pro B70 | 31.2 GiB | 32 GiB of real VRAM |
| Arc iGPU | 25.3 GiB | **zero VRAM** — reporting a share of system RAM |

System RAM is 31.5 GiB — both numbers are close to it. Any size-based rule either keeps the iGPU or drops the real card.

The actual criterion is the **PCI bus location**: the iGPU sits on the chipset at **bus 0**; a discrete card occupies a slot with a higher bus number (bus 30 for the B70). Windows records this per adapter at:

```
HKLM\SYSTEM\CurrentControlSet\Enum\PCI\<device-id>\<instance>\LocationInformation
```

as `(bus, device, function)`, combined with the display name from the adapter's driver key to map SYCL devices.

If that information can't be read, the tool **keeps every GPU rather than none** — waking one extra card is harmless; protecting nothing is the problem.

## Requirements

- Windows 10 or 11
- A discrete GPU. The package is built on SYCL, so it targets **Intel** Arc (A-series, B-series, Pro). The card may be headless.
- **No Intel oneAPI installation** — the runtimes ship in the zip.

> The idle-reclaim behaviour isn't Intel-only (AMD cards have the same reports), but this program needs an Intel GPU to run.

## What's in the zip

| File | Purpose |
| --- | --- |
| `keep-vram-alive.cmd` | **double-click this to start** |
| `gpu-keepalive.exe` | Main program |
| `sycl9.dll`, `ur_*.dll`, `libmmd.dll`, `tbb12.dll` | SYCL runtimes — must sit next to the exe |

**Don't move the exe out of the folder** — it needs those DLLs beside it.

## Autostart (optional)

Put a shortcut to `keep-vram-alive.cmd` in:

```
%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup
```

Or create a "at logon" scheduled task.

## Verify it works

With the model loaded and idle, check Task Manager (Performance → GPU → Dedicated GPU memory), or:

```powershell
(Get-Counter '\GPU Process Memory(*)\Dedicated Usage').CounterSamples |
  Where-Object { $_.CookedValue -gt 100MB } |
  Select-Object InstanceName, @{N='MiB';E={[math]::Round($_.CookedValue/1MB,0)}}
```

While the tool runs, the number stays put even if you do nothing; stop the tool and the number drops within a minute or two.

## FAQ

**Exits immediately on double-click, or reports 0xC0000135.**
Missing SYCL runtimes. Every DLL from the zip must sit next to `gpu-keepalive.exe`.

**Reports `error: no GPU device name contains "..."`.**
The name didn't match. Run `--list` first and use the printed name.

**The card never goes idle / it locks a card I don't want locked.**
Use `--name` or `--index` for a single card, or `--watch-process` to limit it to one program.

**The tool is running but VRAM still drops.**
Two possibilities: the interval is too long (try `--interval-ms 10000`), or the wrong card was chosen. Check the line printed at startup; if it picked the iGPU, specify the card with `--name`.

## References

This problem is well documented in the community:

- [llama.cpp issue #25646](https://github.com/ggml-org/llama.cpp/issues/25646) — idle Intel dGPU weights evicted; prompt eval 174.41 → 1.93 tok/s
- [llama.cpp discussion #26196](https://github.com/ggml-org/llama.cpp/discussions/26196) — same symptoms, Arc Pro B70 + Windows 11
- [llama.cpp PR #25214](https://github.com/ggml-org/llama.cpp/pull/25214), [PR #29267](https://github.com/ggml-org/llama.cpp/pull/29267) — upstream keepalive efforts for this
- Sockless, "Keeping Intel GPU VRAM Alive" — the same SYCL no-op-kernel idea

---

<a id="chinese"></a>

防止 Windows 在显卡空闲时把显存内容换出到系统内存。**程序会自己找到独立显卡，双击就能用。**

用于未接显示器时，Windows 系统上载入 LLM 权重的 Intel 独显在一分钟内将显存逐出到内存，导致开启下一段对话等待时间过长问题的解决方案。

## 下载

到 [**Releases**](../../releases/latest) 下载 `gpu-keepalive-win64.zip`，解压后双击 `keep-vram-alive.cmd` 即可。

程序会自己找到独立显卡，**不需要安装 Intel oneAPI**（运行库已打包在 zip 里）。

## 自己编译

本仓库就是完整源码。需要 [Intel oneAPI Base Toolkit](https://www.intel.com/content/www/us/en/developer/tools/oneapi/base-toolkit.html)（含 DPC++/C++ 编译器与 SYCL）：

```
build.cmd
```

或手动：

```
icx -fsycl /EHsc -O2 keepalive.cpp -o gpu-keepalive.exe
```

编译出的 `gpu-keepalive.exe` 依赖 `sycl9.dll` 等几个 Intel 运行库，它们在本机 oneAPI 安装目录里；要发给别人用请按 Releases 里那个 zip 的组织方式打包。

| 文件 | 说明 |
| --- | --- |
| `keepalive.cpp` | 全部源码（单文件） |
| `keep-vram-alive.cmd` | 启动脚本 |
| `build.cmd` | 一键编译 |
| `LICENSE` | MIT |

## 它解决的问题

Windows 的显示驱动会在显卡一段时间没有收到任何 GPU 提交后，把它的驻留内存降级（demote）掉。

在没接显示器的 Intel Arc Pro B70 上实测：一个 8 GiB 的分配块**闲置约 90 秒就完全消失**。

这对本地跑大模型很致命——引擎仍然认为模型"已加载"，但权重其实已经被搬到系统内存、再落到页面文件里。下一个请求得把全部权重重新搬回显存。有报告实测：prompt 处理速度从 174 tok/s 掉到 1.9 tok/s。

用真实的 35B MoE 模型测（不发任何请求，纯闲置）：

| 空闲时间 | 引擎占用显存 |
| --- | --- |
| 2 秒 | 26,588 MiB |
| 65 秒 | 15,725 MiB |
| 99 秒 | 3,949 MiB |
| 193 秒 | **0 MiB** |

全程进程都活着、也能正常响应，**消失的只有显存**。

## 修复原理

`gpu-keepalive.exe` 会按固定间隔提交一个**什么都不做的 GPU 内核**。提交动作本身就算 GPU 活动，驱动的空闲计时器被不断重置，显存就不会被回收。这个内核不做任何计算，因此不会干扰卡上其他程序。

同样是 8 GiB 分配块的对照实测：

| | 结果 |
| --- | --- |
| 不用本程序 | 8267.8 MiB → **0 MiB**（保留 0%）|
| 用本程序 | 8267.8 MiB → **8267.8 MiB**（保留 100%）|

**默认间隔 30 秒。** 实测到的驱逐触发点约在 45～60 秒（随内存压力浮动），30 秒留出了明显余量。

开销：常驻内存约 85 MB，跑几十分钟累计 CPU 只有几秒。

## 使用方法

**双击 `keep-vram-alive.cmd` 就行**——它会自动识别独立显卡并保持其显存驻留。

需要更精细的控制时，在命令行指定：

```
keep-vram-alive.cmd                      自动检测，锁定独立显卡
keep-vram-alive.cmd --list               列出找到的显卡，以及哪些会被锁定
keep-vram-alive.cmd --watch-process 名称  只在指定程序运行时才工作
keep-vram-alive.cmd --name "B580"        只锁定名字含 B580 的显卡
keep-vram-alive.cmd --index 1            只锁定编号为 1 的显卡
keep-vram-alive.cmd --all-gpus           锁定全部显卡（含核显）
keep-vram-alive.cmd --interval-ms 10000  改提交间隔（默认 30000，即 30 秒）
```

### 建议用 `--watch-process`

它让程序**只在指定进程运行时才提交内核**，模型没加载时就不占用 GPU：

```
keep-vram-alive.cmd --watch-process llama-server
keep-vram-alive.cmd --watch-process xestrata-engine
```

（写进程名，不带 `.exe`。）

### 用 `--list` 确认判断结果

```
[0] Intel(R) Arc(TM) Pro B70 Graphics   (level_zero)  [discrete - will be kept]
[1] Intel(R) Arc(TM) Graphics           (level_zero)  [integrated - skipped]
[2] Intel(R) Arc(TM) Graphics           (opencl)      [integrated - skipped]
[3] Intel(R) Arc(TM) Pro B70 Graphics   (opencl)      [discrete - will be kept]
```

上面一张卡出现两次（OpenCL 和 Level Zero 各一次）。程序对每张物理显卡**只建一个提交队列**，所以不会重复工作。

## 怎么判断哪个是独显

**不是看显存大小。** 在这台机器上：

| 显卡 | 报告的 global_mem_size | 实际情况 |
| --- | --- | --- |
| Arc Pro B70 | 31.2 GiB | 32 GiB 真实显存 |
| Arc 核显 | 25.3 GiB | **零显存**，报的是系统内存的份额 |

系统内存是 31.5 GiB——两个数字都接近它。任何按大小判断的规则，不是留下核显，就是误删真卡。

实际采用的判据是 **PCI 总线位置**：核显集成在芯片组上，固定在**总线 0**；独显占用插槽，总线号更高（B70 是总线 30）。

Windows 把这个信息记在每个适配器的：

```
HKLM\SYSTEM\CurrentControlSet\Enum\PCI\<设备ID>\<实例>\LocationInformation
```

格式为 `(总线, 设备, 功能)`，再配合同一适配器驱动键里的显示名称，就能把 SYCL 设备对应过去。

如果读不到这些信息，程序会**保留全部显卡而不是一个都不留**——多唤醒一张卡无害，什么都不保护才是问题。

## 系统要求

- Windows 10 或 11
- 一块独立显卡。本包基于 SYCL 构建，因此面向 **Intel** Arc（A 系列、B 系列、Pro）。显卡可以不接显示器。
- **不需要安装 Intel oneAPI**——运行库已经放在压缩包里。

> Windows 的这个空闲回收行为并非 Intel 独有（AMD 显卡也有同样报告），但本程序需要 Intel 显卡才能运行。

## 压缩包内文件

| 文件 | 用途 |
| --- | --- |
| `keep-vram-alive.cmd` | **双击这个启动** |
| `gpu-keepalive.exe` | 主程序 |
| `sycl9.dll`、`ur_*.dll`、`libmmd.dll`、`tbb12.dll` | SYCL 运行库，必须和 exe 放在同一目录 |

**不要把 exe 单独拿出来**——它依赖同目录的这些 DLL。

## 开机自启（可选）

把 `keep-vram-alive.cmd` 的快捷方式放进：

```
%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup
```

或者做成"登录时触发"的计划任务。

## 怎么确认它生效了

模型加载好并空闲时，用任务管理器看（性能 → GPU → 专用 GPU 内存），或者：

```powershell
(Get-Counter '\GPU Process Memory(*)\Dedicated Usage').CounterSamples |
  Where-Object { $_.CookedValue -gt 100MB } |
  Select-Object InstanceName, @{N='MiB';E={[math]::Round($_.CookedValue/1MB,0)}}
```

保持本程序运行时，你什么都不操作这个数字应该保持不变；把它停掉，一两分钟内就会掉下去。

## 常见问题

**双击后立刻退出，或报 0xC0000135。**
说明缺 SYCL 运行库。压缩包里所有 DLL 都必须和 `gpu-keepalive.exe` 放在一起。

**报 `error: no GPU device name contains "..."`。**
名字没匹配上。先运行 `--list`，照它打印的名字填。

**显卡一直不进入空闲 / 锁了我不想锁的卡。**
用 `--name` 或 `--index` 指定单张卡，或用 `--watch-process` 限定只在某个程序运行时工作。

**程序在跑，但显存照样掉。**
两种可能：一是间隔太长（可试 `--interval-ms 10000`），二是选错了卡。看启动时打印的那行，确认选的是你以为的那张；如果选到了核显，用 `--name` 指定。

## 背景资料

这个问题社区里记录很多：

- [llama.cpp issue #25646](https://github.com/ggml-org/llama.cpp/issues/25646) —— 空闲的 Intel 独显权重被逐出，prompt 处理 174.41 → 1.93 tok/s
- [llama.cpp discussion #26196](https://github.com/ggml-org/llama.cpp/discussions/26196) —— 同样症状的 Arc Pro B70 + Windows 11 报告
- [llama.cpp PR #25214](https://github.com/ggml-org/llama.cpp/pull/25214)、[PR #29267](https://github.com/ggml-org/llama.cpp/pull/29267) —— 上游为此加的 keepalive 方案
- Sockless《Keeping Intel GPU VRAM Alive》—— 同样的 SYCL 空转内核思路
