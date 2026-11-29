# gki-memdrv

Android GKI 内核内存驱动脚手架：可 insmod 的 `.ko` + 跨进程读写 ioctl + 模块基址枚举 + 可选自隐藏。
定位是「内核侧数据通道」，不是成品外挂。上层功能（ESP / 骨骼 / 断点）在第二阶段按需接。

## 目标环境

| 项 | 值 |
|---|---|
| 设备 | Lenovo TB323FU / Android 16 / arm64 |
| 内核 | `6.12.30-android16-5-g1750f757fabe-ab13938768-4k` |
| vermagic | `6.12.30-android16-5-maybe-dirty-4k SMP preempt mod_unload modversions aarch64` |
| 关键配置 | `CONFIG_MODULES=y` / `CONFIG_MODVERSIONS=y` / `CONFIG_CFI_CLANG=y` / `CONFIG_STRICT_MODULE_RWX=y` / `CONFIG_ARM64_VA_BITS=39` / `MODULE_SIG_FORCE` 未启用 |
| root | KernelSU-Next v3.4.2 + susfs4ksu |

`MODVERSIONS` 需要正确的 `module_layout` CRC，`CFI_CLANG` 需要 KCFI 编译，两者都靠 **DDK 容器**（`ghcr.io/ylarod/ddk:android16-6.12-*`）里的 `Module.symvers` 与 clang 补齐——手搓编译容易在 `disagrees about version of symbol module_layout` 卡死。

## 构建

推上去 GitHub 自动编，不用本地环境：

```
push → .github/workflows/build.yml
  kmod   : container ghcr.io/ylarod/ddk:<kmi>  → make -C driver
  client : NDK cmake → arm64-v8a 静态可执行
  bundle : 打包 ko + client
```

产物在 Actions run 页面的 `Artifacts`：`gki-memdrv-android16-6.12` / `gki-memdrv-client`。

本地有 Docker 时等价命令：

```bash
docker run --rm -v "$PWD":/w -w /w/driver ghcr.io/ylarod/ddk:android16-6.12-20260828 make
```

## 部署与验证

```bash
adb push gki_memdrv.ko /data/adb/agentd/bin/
adb push drvctl /data/adb/agentd/bin/ && adb shell chmod 755 /data/adb/agentd/bin/drvctl

su -c 'insmod /data/adb/agentd/bin/gki_memdrv.ko'
dmesg | tail -3                          # 应看到 "[kd_7f3a91c2] loaded abi=..."
ls -l /dev/kd_7f3a91c2

drvctl info                              # 握手 + 能力
drvctl find MainThread-UE4               # 拿游戏 pid
drvctl base <pid> libUE4.so              # 模块基址
drvctl read <pid> <base+0x181bc008> 8    # 读 GEngine
drvctl vmas <pid> 200                    # 映射一览
```

KernelSU 环境下若 `insmod` 报符号问题，改用：

```bash
ksud insmod /data/adb/agentd/bin/gki_memdrv.ko
```

## ioctl ABI

见 `driver/include/drv_uapi.h`，`PING` 返回魔数 `0x1008A1C3`，握手不过就退出。

| 命令 | 作用 |
|---|---|
| `0x00 PING` | 握手，返回魔数 |
| `0x01 VERSION` | ABI / 页大小 / VA_BITS / 能力位 |
| `0x0B READ` | 跨进程读（页表遍历，支持 1G/2M 大页） |
| `0x0C WRITE` | 跨进程写（仅放行 `VM_WRITE` 且非 `VM_IO` 的 VMA） |
| `0x10 MODULE_BASE` | 按模块名取 `vm_start` |
| `0x11 FIND_TASK` | comm / cmdline 子串找 pid |
| `0x12 DUMP_VMAS` | 枚举目标映射 |
| `0x13 READ_MULTI` | 一次 mm-lock 批量读（ESP 主路径） |

单次读写上限 16 MiB，跨页自动切片。

## 自隐藏（默认关闭）

`make HIDE_SELF_MODULE=1` 会：

1. `list_del(&__this_module.list)` → `/proc/modules`、`lsmod` 看不到
2. `kobject_del(&THIS_MODULE->mkobj.kobj)` → `/sys/module` 不出现

**副作用**：隐藏后 `rmmod` 会崩，只能重启；调试阶段保持 0，打通后再开。

设备节点名通过 `DEV_NAME=` 覆盖，换名后客户端用 `-DDRV_DEV_PATH` 重编或改宏。

## 路线图

- [x] 阶段 1：握手、跨进程读写、模块基址、VMA 枚举、批量读
- [ ] 阶段 2：PTE 改属性 → 代码段写（inline patch）
- [ ] 阶段 3：每线程硬件断点 / 观察点（`modify_user_hw_breakpoint`）
- [ ] 阶段 4：`reboot()` 魔数握手取 fd，彻底不要 `/dev` 节点
- [ ] 阶段 5：`filldir64` kprobe 隐藏 pid / 文件名

## 反检测注意

- 不做 `sys_call_table` hook（5.10+ 是重点扫描项）
- 不用 `ptrace`（`TracerPid` 一眼可见）
- 读时先 `pfn_valid`，不碰未映射页（否则 `min_flt` 侧信道暴露）
- ioctl 批量读 > 单字段轮询（时序规律是 ACE 的观察面）
- 隐藏开关与 `dmesg` 日志级别分开发布：release 只留 error

## License

GPL-2.0（内核模块必须 GPL 才能用 `kallsyms_lookup_name` 等导出符号）

## 实测记录（2026-11-29 / Lenovo TB323FU / 6.12.30-android16-5）

| 步骤 | 结果 |
|---|---|
| 构建 | GitHub Actions #4 全绿（kmod android16-6.12 + client arm64） |
| insmod | `RC=0`，生成 `/dev/kd_7f3a91c2`（`crw------- root root 10,97`） |
| 握手 | `0x1008a1c3` |
| ABI | `1.0.0`，page=4096，va_bits=39，features=`RW|MULTI` |
| find | `MainThread-UE4` 与 `com.tencent.tmgp.pubgmhd` 都命中 **pid 3592** |
| libUE4.so | base=`0x7b19e01000` size=`0x183e9000`（与历史 frida dump 的 BaseAddress 完全一致） |

### UE4 数据链真机验证

```
libUE4.so            0x7b19e01000
GEngine  (+0x181BC008)      -> 0x0000007ACE641120
GameViewport (UEngine+0x8E8)-> 0x0000007B52E37780
World    (Viewport+0x78)    -> 0x00000079D2518080
GameState   (World+0xAD8)   -> 0x0000007A3CBD5580
PersistentLevel(World+0xB8) -> 0x00000079BBE23740
GameInstance(World+0xB20)   -> 0x0000007AC51D30D0
```

四条跳全部返回合法堆指针，链可用。

### vermagic 结论（KMI 的真相）

编出来的模块：`vermagic=6.12.76-4k SMP preempt mod_unload modversions aarch64`
设备内核：`6.12.30-android16-5-g1750f757fabe-ab13938768-4k`

**直接加载成功**。GKI 的 KMI 机制只认 `android16-6.12` 这条分支的 ABI，patch 版本号（6.12.30 vs 6.12.76）不参与拦截。这就是 KernelSU 的 LKM 能一份 ko 跨机型的同一套机制——不用改 vermagic，不用 ksud 特殊通道。

### GKI 裁剪的符号

43 个未定义符号里只有 1 个 MISS：

```
MISS get_cmdline
```

`get_cmdline` 没进 `__ksymtab`。改成用页表遍历直接读 `mm->arg_start` 的 argv[0]，包名匹配照样工作。

## 引擎阶段实测（2026-11-29 第二轮）

### SCAN 批量引擎：可用

一次 ioctl 走完 `World -> PersistentLevel -> Actors` 并把每个 actor 的三个字段打包回用户态：

```
World   = 0x709b6c1a80
Level   = 0x70ae819ba0
Actors  = data 0x70c42ab0a0  num 245
SCAN    r=0 elem_size=32 count=186 fields_ok=558
  [00] obj=0x709b60c040 class=0x71954fd780 root=0x0
  [01] obj=0x709b901a80 class=0x71950888c0 root=0x7140089280
  [04] obj=0x709c35e680 class=0x70d5d17080 root=0x7166bbaf00 pstate=0x7f4dc
```

245 个 actor、186 条成功解引用、558 个字段值，全部在一次 mm-lock 内完成。
这就是给 overlay 用的性能主路径：每帧一次 ioctl，不再逐字段往返。

字段描述在用户态下发（`off/size` 数组），所以游戏更新只需要改 `offsets.json`，不用重编内核。

### reboot() 魔数握手：被 KernelSU 抢占同一 hook 点

重启后**未加载本模块**时，`/sys/kernel/debug/kprobes/list` 里已经有 2 条：

```
0000000000000000  k  __arm64_sys_reboot+0x0
0000000000000000  k  __arm64_sys_reboot+0x0
```

这是 KernelSU-Next 自己的 su 通道（它就是用 `__arm64_sys_reboot` 做 kprobe 的）。
本模块再注册第 3 条，`register_kprobe` 返回 0、`kprobes/list` 里也能看到，但 `pre_handler` 从不被执行——
实测 `HS_STATS` 命中计数在触发 reboot syscall 前后完全不变。

对照实验：用 tracefs 单独挂 `p:rbtest __arm64_sys_reboot`（模块未加载时）能正常命中并写入 trace buffer，
说明 kprobe 机制本身没问题，是 KSU 已占位导致的叠加冲突。

**结论**：本机不要走 reboot 握手，保留 `/dev` 节点通道。设备节点名用 `DEV_NAME=` 换成不显眼的，
隐藏靠 `HIDE_SELF_MODULE=1`（摘 `/proc/modules` + `/sys/module`）。

### 当前能力矩阵

| 能力 | 状态 |
|---|---|
| 跨进程读 / 写 | 可用 |
| 模块基址 / VMA 枚举 | 可用 |
| 进程查找（comm + argv0） | 可用 |
| SCAN 批量提取 | 可用（本阶段核心） |
| 握手 reboot 通道 | 被 KSU 占用，不可用 |
| 硬件断点 | 未实现（符号 `modify_user_hw_breakpoint` GKI 未导出，需走 `register_wide_hw_breakpoint` + pid 过滤） |
| PTE 改属性 / 代码 patch | 未实现 |
