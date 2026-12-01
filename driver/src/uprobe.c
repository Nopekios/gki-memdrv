// uprobe.c — 用户态函数探针（陀螺仪落点）
//
// 为什么是 uprobe 而不是注入：
//   system_server 里 dlopen 一个 so 再 inline hook，会在目标进程的 /proc/pid/maps
//   留下非系统路径的可执行映射，而且 Arkai/PLT hook 改的正是 .text 头几个字节，
//   撞 libtersafe 的 inline_hook_opcode_dismatch。
//   uprobe 的代价是"内核在目标函数入口放一条 BRK"——那一条指令同样被改过，
//   所以落点要选游戏侧不做 opcode 校验的函数（见 docs/SECURITY-SURFACE.md §11.5）。
//
// 符号解析（这段是这套东西能不能跑的关键）：
//   GKI 只导出 KMI 白名单，实测设备上 uprobe_register / uprobe_unregister_* /
//   filp_open / copy_to_user_nofault 的 __ksymtab 全是空的，直接引用会在 insmod
//   时报 Unknown symbol（编译期看不出来，DDK 的 Module.symvers 是完整内核的符号表）。
//   但 register_kprobe 是导出的，而 kprobe 内部按符号名走 kallsyms 解析，
//   不受 __ksymtab 限制 —— 所以用它把地址捞出来，转成函数指针调用。
//
// 生命周期：bind 拿 inode -> uprobe_register；unbind 时 nosync + sync + iput。
// sync 不能省，它等 RCU 宽限期确认没有 handler 还在跑，少了这句紧接 kfree 就是 UAF。
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/uprobes.h>
#include <linux/kprobes.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/fs.h>
#include <linux/namei.h>
#include <linux/path.h>
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/errno.h>

#include "drv_uapi.h"
#include "drv_internal.h"

/* sensors_event_t 字段布局（AOSP 标准，上机必须核对）
 *   0x00 version(int32)  0x04 sensor(int32)  0x08 type(int32)  0x0C reserved0
 *   0x10 timestamp(int64)
 *   0x18 data[0..]  -> gyro 的 x / y / z
 */
#define SEV_TYPE_OFF   0x08
#define SEV_DATA_OFF   0x18
#define SEV_TYPE_GYRO  4
#define SEV_TYPE_GYROU 16

/* ---- 通过 kprobe 解析出来的内核函数指针 ----
   签名必须和内核完全一致，KCFI 会在间接调用点做类型校验。 */
typedef struct uprobe *(*fn_uprobe_register)(struct inode *, loff_t, loff_t,
					     struct uprobe_consumer *);
typedef void (*fn_uprobe_unreg_nosync)(struct uprobe *, struct uprobe_consumer *);
typedef void (*fn_uprobe_unreg_sync)(void);
typedef long (*fn_copy_to_user_nofault)(void __user *, const void *, size_t);

static fn_uprobe_register      p_uprobe_register;
static fn_uprobe_unreg_nosync  p_uprobe_unreg_nosync;
static fn_uprobe_unreg_sync    p_uprobe_unreg_sync;
static fn_copy_to_user_nofault p_copy_to_user_nofault;

struct drv_probe {
	struct uprobe_consumer uc;
	struct uprobe         *uprobe;
	struct inode          *ino;
	u64                    offset;
	u32                    kind;
	struct list_head       node;
};

static LIST_HEAD(g_probes);
static DEFINE_MUTEX(g_probe_lock);
static struct drv_uprobe_stat g_stat;

/* 用 kprobe 拿符号地址：register_kprobe 按名字解析，绕开 __ksymtab */
static void *kprobe_resolve(const char *name)
{
	struct kprobe kp;
	void *addr = NULL;

	memset(&kp, 0, sizeof(kp));
	kp.symbol_name = name;

	if (register_kprobe(&kp) != 0) {
		DLOGE("kprobe_resolve: %s not found", name);
		return NULL;
	}
	addr = (void *)kp.addr;
	unregister_kprobe(&kp);
	return addr;
}

int drv_uprobe_init(void)
{
	p_uprobe_register     = (fn_uprobe_register)kprobe_resolve("uprobe_register");
	p_uprobe_unreg_nosync = (fn_uprobe_unreg_nosync)kprobe_resolve("uprobe_unregister_nosync");
	p_uprobe_unreg_sync   = (fn_uprobe_unreg_sync)kprobe_resolve("uprobe_unregister_sync");
	p_copy_to_user_nofault = (fn_copy_to_user_nofault)kprobe_resolve("copy_to_user_nofault");

	if (!p_uprobe_register || !p_uprobe_unreg_nosync || !p_uprobe_unreg_sync) {
		DLOGE("uprobe api unresolved: reg=%px nosync=%px sync=%px",
		      p_uprobe_register, p_uprobe_unreg_nosync, p_uprobe_unreg_sync);
		return -ENOSYS;
	}
	if (!p_copy_to_user_nofault)
		DLOGE("copy_to_user_nofault unresolved, gyro writes will be skipped");

	DLOGI("uprobe api ready: reg=%px nosync=%px sync=%px writenofault=%px",
	      p_uprobe_register, p_uprobe_unreg_nosync, p_uprobe_unreg_sync,
	      p_copy_to_user_nofault);
	return 0;
}

static int probe_handler(struct uprobe_consumer *uc, struct pt_regs *regs)
{
	struct drv_probe *p = container_of(uc, struct drv_probe, uc);
	unsigned long evp = regs->regs[0];
	u32 type = 0;
	float xy[2];

	g_stat.hits++;
	g_stat.last_x0 = evp;

	/* 只计数探针：先验命中，不改数据 */
	if (p->kind != DRV_UPROBE_KIND_GYRO)
		return 0;

	if (!evp || !p_copy_to_user_nofault) {
		g_stat.err++;
		return 0;
	}

	/* handler 跑在目标进程上下文但处于原子状态，只能用 nofault 版本 */
	if (copy_from_user_nofault(&type, (void __user *)(evp + SEV_TYPE_OFF), sizeof(type))) {
		g_stat.err++;
		return 0;
	}
	g_stat.last_type = type;

	if (type != SEV_TYPE_GYRO && type != SEV_TYPE_GYROU)
		return 0;

	if (!drv_gyro_snap(&xy[0], &xy[1]))
		return 0;

	if (p_copy_to_user_nofault((void __user *)(evp + SEV_DATA_OFF), xy, sizeof(xy))) {
		g_stat.err++;
		return 0;
	}

	g_stat.writes++;
	return 0;
}

static struct inode *probe_inode(const char *path)
{
	struct path p;
	struct inode *ino;

	/* kern_path 和 igrab 在设备上是导出的（实测 __ksymtab 有），可以直接用 */
	if (kern_path(path, LOOKUP_FOLLOW, &p)) {
		DLOGE("uprobe: path not found: %s", path);
		return NULL;
	}

	ino = igrab(d_inode(p.dentry));
	path_put(&p);

	if (!ino)
		DLOGE("uprobe: igrab failed: %s", path);
	return ino;
}

static long probe_bind(struct drv_uprobe_req *req)
{
	struct drv_probe *p;
	struct drv_probe *it;
	long ret;

	mutex_lock(&g_probe_lock);
	list_for_each_entry(it, &g_probes, node) {
		if (it->offset == req->offset) {
			mutex_unlock(&g_probe_lock);
			return -EEXIST;
		}
	}
	mutex_unlock(&g_probe_lock);

	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->offset = req->offset;
	p->kind = req->kind;
	p->uc.handler = probe_handler;
	INIT_LIST_HEAD(&p->node);

	p->ino = probe_inode(req->path);
	if (!p->ino) {
		kfree(p);
		return -ENOENT;
	}

	/* 6.12 的签名是 4 参：ref_ctr_offset 传 0（不用 USDT 引用计数） */
	p->uprobe = p_uprobe_register(p->ino, p->offset, 0, &p->uc);
	if (IS_ERR(p->uprobe)) {
		ret = PTR_ERR(p->uprobe);
		DLOGE("uprobe_register failed: %ld off=0x%llx", ret, req->offset);
		p->uprobe = NULL;
		iput(p->ino);
		kfree(p);
		g_stat.err++;
		return ret;
	}

	mutex_lock(&g_probe_lock);
	list_add(&p->node, &g_probes);
	g_stat.active++;
	mutex_unlock(&g_probe_lock);

	DLOGI("uprobe bound: %s +0x%llx kind=%u", req->path, req->offset, req->kind);
	return 0;
}

static void probe_detach(struct drv_probe *it)
{
	p_uprobe_unreg_nosync(it->uprobe, &it->uc);
	p_uprobe_unreg_sync();
	iput(it->ino);
	kfree(it);
}

static long probe_unbind(struct drv_uprobe_req *req)
{
	struct drv_probe *it;
	struct drv_probe *tmp;
	int n = 0;

	mutex_lock(&g_probe_lock);
	list_for_each_entry_safe(it, tmp, &g_probes, node) {
		if (req->offset && it->offset != req->offset)
			continue;

		list_del(&it->node);
		mutex_unlock(&g_probe_lock);

		probe_detach(it);

		mutex_lock(&g_probe_lock);
		g_stat.active--;
		n++;
	}
	mutex_unlock(&g_probe_lock);

	return n ? 0 : -ENOENT;
}

long drv_uprobe_ctl(struct drv_uprobe_req *req)
{
	if (!p_uprobe_register)
		return -ENOSYS;

	if (req->op == DRV_UPROBE_BIND) {
		if (req->path[sizeof(req->path) - 1] != '\0')
			return -EINVAL;
		return probe_bind(req);
	}
	if (req->op == DRV_UPROBE_UNBIND)
		return probe_unbind(req);

	return -EINVAL;
}

struct drv_uprobe_stat *drv_uprobe_stat(void)
{
	return &g_stat;
}

void drv_uprobe_exit(void)
{
	struct drv_probe *it;
	struct drv_probe *tmp;

	mutex_lock(&g_probe_lock);
	list_for_each_entry_safe(it, tmp, &g_probes, node) {
		list_del(&it->node);
		mutex_unlock(&g_probe_lock);

		probe_detach(it);

		mutex_lock(&g_probe_lock);
		g_stat.active--;
	}
	mutex_unlock(&g_probe_lock);
}
