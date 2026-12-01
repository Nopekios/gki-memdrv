// drv_internal.h — 驱动内部接口
#ifndef DRV_INTERNAL_H
#define DRV_INTERNAL_H

#include <linux/types.h>
#include <linux/sched.h>
#include <linux/fs.h>

#include "drv_uapi.h"

/* ---- 编译期开关（Kbuild 用 -D 覆盖） ---- */
#ifndef KCFG_DEV_NAME
#define KCFG_DEV_NAME     "kd_7f3a91c2"   /* 随机 8 位，别叫 hack / cheat / esp */
#endif
#ifndef KCFG_HIDE_MODULE
#define KCFG_HIDE_MODULE  0               /* 1 = 从 /proc/modules 与 /sys/module 摘除 */
#endif
#ifndef KCFG_VERBOSE_LOG
#define KCFG_VERBOSE_LOG  1
#endif

#if KCFG_VERBOSE_LOG
#define DLOGI(fmt, ...) pr_info("[%s] " fmt, KCFG_DEV_NAME, ##__VA_ARGS__)
#else
#define DLOGI(fmt, ...) do { } while (0)
#endif
#define DLOGE(fmt, ...) pr_err("[%s] " fmt, KCFG_DEV_NAME, ##__VA_ARGS__)

/* ---- memory.c ---- */
struct task_struct *drv_get_task(pid_t pid);
void drv_put_task(struct task_struct *t);
long drv_read_mem(pid_t pid, u64 va, void __user *dst, u32 size);
long drv_write_mem(pid_t pid, u64 va, const void __user *src, u32 size);
long drv_read_multi(pid_t pid, const u64 __user *addrs, const u64 __user *bufs,
		    const u32 __user *sizes, u32 count, u32 *ok_count);

u64 drv_walk(struct mm_struct *mm, u64 va);

/* ---- base_enum.c ---- */
long drv_module_base(pid_t pid, const char __user *uname, u64 *base, u64 *vmsize);
long drv_find_task(const char __user *ucomm, u32 len, pid_t *out_pid);
long drv_dump_vmas(pid_t pid, void __user *ubuf, u32 max, u32 *count);

/* ---- scan.c ---- */
long drv_scan(struct drv_scan_req *req);

/* ---- handshake.c ---- */
int drv_handshake_register(void);
struct drv_hs_stats *drv_hs_get(void);
void drv_handshake_unregister(void);

/* ---- conceal.c ---- */
void drv_conceal_module(void);
void drv_unconceal_module(void);

/* ---- gyro.c ---- */
void drv_gyro_set(const struct drv_gyro *in);   /* ioctl 侧：进程上下文 */
int  drv_gyro_snap(float *x, float *y, float *blend); /* handler 侧：原子上下文，只读 */
s64  drv_gyro_writes(void);

/* ---- uprobe.c ---- */
int  drv_uprobe_init(void);     /* 用 kprobe 解析 uprobe API 地址 */
long drv_uprobe_ctl(struct drv_uprobe_req *req);
struct drv_uprobe_stat *drv_uprobe_stat(void);
void drv_uprobe_exit(void);

/* ---- comm.c ---- */
extern const struct file_operations drv_fops;

#endif /* DRV_INTERNAL_H */
