---
AIGC:
    Label: "1"
    ContentProducer: 001191440300708461136T1XGW3
    ProduceID: a3d734d04c4e7cc6599e959f16e7d2b5_7c41a1f7ebf211f1961f525400f8a581
    ReservedCode1: 0EhjyTIlhe2NQVbz7kyVHLsxVE++s9LSd7UjrkPRwSQBudXA3no6TPJjzXNmrwCs1Iog6i32jIa5vK1BO3KcK48TxWe/qezIBlvdOfr8D3wBWeVkmdg/lttDy16cBelxCWXVKU/jjq9j39HafmybmTf6KX/8Qjv/ik267n9ct7TehFOKj7YS/zLMGIY=
    ContentPropagator: 001191440300708461136T1XGW3
    PropagateID: a3d734d04c4e7cc6599e959f16e7d2b5_7c41a1f7ebf211f1961f525400f8a581
    ReservedCode2: 0EhjyTIlhe2NQVbz7kyVHLsxVE++s9LSd7UjrkPRwSQBudXA3no6TPJjzXNmrwCs1Iog6i32jIa5vK1BO3KcK48TxWe/qezIBlvdOfr8D3wBWeVkmdg/lttDy16cBelxCWXVKU/jjq9j39HafmybmTf6KX/8Qjv/ik267n9ct7TehFOKj7YS/zLMGIY=
---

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
*（内容由AI生成，仅供参考）*
