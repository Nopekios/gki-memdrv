// uprobe.c — 用户态函数探针（陀螺仪落点）
//
// 为什么是 uprobe 而不是注入：
//   system_server 里 dlopen 一个 so 再 inline hook，会在目标进程的 /proc/pid/maps
//   留下非系统路径的可执行映射，而且 PLT hook 改的正是 .text 头几个字节，
//   撞 libtersafe 的 inline_hook_opcode_dismatch。
//   uprobe 的代价是"内核在目标函数入口放一条 BRK"——那一条指令同样被改过，
//   所以落点要选游戏侧不做 opcode 校验的函数。
//
// 符号解析（这套东西能不能跑的关键）：
//   GKI 只导出 KMI 白名单。实测设备上 uprobe_register / uprobe_unregister_* /
//   filp_open / copy_to_user_nofault 的 __ksymtab 全是空的，直接引用会在 insmod
//   时报 Unknown symbol（编译期看不出来，DDK 的 Module.symvers 是完整内核符号表）。
//   但 register_kprobe 是导出的，而 kprobe 内部按符号名走 kallsyms 解析，
//   绕开 __ksymtab —— 所以用它把地址捞出来，转成函数指针调用。
//
// 参数位置不写死：同一个概念在 .so 里签名各异，实测两个真实落点：
//   SensorEventQueue::write(this, tube, ASensorEvent* ev, size_t n)  -> ev=x2, n=x3
//   convertToSensorEvent(const Event& in, sensors_event_t* out)      -> out=x1, 单元素
//   所以 arg_ptr / arg_cnt / elem_size 由用户态下发。
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/uprobes.h>
#include <linux/kprobes.h>
#include <linux/uaccess.h>
#include <linux/mm.h>		/* untagged_addr */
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

#define MAX_EVENTS_PER_CALL  64	/* 防御：异常 count 不要遍历太久 */

struct drv_probe {
	struct uprobe_consumer uc;
	struct uprobe         *uprobe;
	struct inode          *ino;
	u64                    offset;
	u32                    kind;
	u8                     arg_ptr;
	u8                     arg_cnt;
	u8                     elem_size;
	u8                     type_code;
	struct list_head       node;
};

/* 事件计数：probabilistic blending 用，纯整数 */
static u32 g_evtick;

static LIST_HEAD(g_probes);
static DEFINE_MUTEX(g_probe_lock);
static struct drv_uprobe_stat g_stat;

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
		DLOGE("copy_to_user_nofault unresolved, events will not be rewritten");

	DLOGI("uprobe api ready: reg=%px nosync=%px sync=%px writenofault=%px",
	      p_uprobe_register, p_uprobe_unreg_nosync, p_uprobe_unreg_sync,
	      p_copy_to_user_nofault);
	return 0;
}

static bool type_wanted(u8 sel, u32 type)
{
	if (sel == 0xFF)
		return true;
	if (sel == DRV_EV_TYPE_ACCEL)
		return type == DRV_EV_TYPE_ACCEL;

	return type == DRV_EV_TYPE_GYRO || type == DRV_EV_TYPE_GYROU;
}

static int probe_handler(struct uprobe_consumer *uc, struct pt_regs *regs)
{
	struct drv_probe *p = container_of(uc, struct drv_probe, uc);
	unsigned long base;
	unsigned long cnt;
	unsigned int  stride;
	unsigned int  i;
	float xy[2];
	u32   blend = 0;

	g_stat.hits++;

	if (p->kind != DRV_UPROBE_KIND_GYRO)
		return 0;

	if (!p_copy_to_user_nofault || p->arg_ptr > 7) {
		g_stat.err++;
		return 0;
	}

	base = regs->regs[p->arg_ptr];
	if (!base) {
		g_stat.err++;
		return 0;
	}

	/* 关键：Android 堆指针带 MTE tag。实测 x1 = 0xb40000776fe664d0，
	   高 8 位 0xb4 是 tag，copy_*_user_nofault 不会自动去标签，
	   直接拿带 tag 的地址读会一路 EFAULT —— 表现就是 hits 涨、err 同步涨、writes 恒 0。 */
	base = (unsigned long)untagged_addr((void __user *)base);

	g_stat.last_x0 = base;

	cnt = (p->arg_cnt == 0xFF || p->arg_cnt > 7) ? 1 : regs->regs[p->arg_cnt];
	if (cnt > MAX_EVENTS_PER_CALL)
		cnt = MAX_EVENTS_PER_CALL;

	stride = p->elem_size ? p->elem_size : DRV_EV_SIZE;

	/* 没有输出（或 blend<=0）就整段跳过，别白遍历 */
	if (!drv_gyro_snap(&xy[0], &xy[1], &blend))
		return 0;

	for (i = 0; i < cnt; i++) {
		unsigned long ev = base + (unsigned long)i * stride;
		u32 type = 0;

		if (copy_from_user_nofault(&type, (void __user *)(ev + DRV_EV_TYPE_OFF),
					   sizeof(type))) {
			g_stat.err++;
			continue;
		}
		g_stat.last_type = type;

		if (!type_wanted(p->type_code, type))
			continue;

		/* 按比例介入：每 100 个事件里前 blend 个覆盖，其余放行真实值。
		   不用「真实值 + 修正量*blend」是因为内核模块不能做浮点运算
		   （-mgeneral-regs-only，编译出来是 fmaf/__lesf2，内核不导出这两个符号，
		   insmod 直接 Unknown symbol）。这里全程整数，安全。 */
		g_evtick++;
		if (blend < 100 && (g_evtick % 100) >= blend)
			continue;                  /* 本次放行设备真实数据 */

		if (p_copy_to_user_nofault((void __user *)(ev + DRV_EV_DATA_OFF),
					   xy, sizeof(xy))) {
			g_stat.err++;
			continue;
		}
		g_stat.writes++;
	}

	return 0;
}

static struct inode *probe_inode(const char *path)
{
	struct path p;
	struct inode *ino;

	/* kern_path 和 igrab 在设备上是导出的（实测 __ksymtab 有） */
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

	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->offset    = req->offset;
	p->kind      = req->kind;
	p->arg_ptr   = req->arg_ptr;
	p->arg_cnt   = req->arg_cnt;
	p->elem_size = req->elem_size;
	p->type_code = req->type_code;
	p->uc.handler = probe_handler;
	INIT_LIST_HEAD(&p->node);

	p->ino = probe_inode(req->path);
	if (!p->ino) {
		kfree(p);
		return -ENOENT;
	}

	/* 查重按 inode + offset：只按 offset 会把不同库的同偏移误判成重复 */
	mutex_lock(&g_probe_lock);
	list_for_each_entry(it, &g_probes, node) {
		if (it->offset == req->offset && it->ino == p->ino) {
			mutex_unlock(&g_probe_lock);
			iput(p->ino);
			kfree(p);
			return -EEXIST;
		}
	}
	mutex_unlock(&g_probe_lock);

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

	DLOGI("uprobe bound: %s +0x%llx kind=%u ptr=x%u cnt=%u stride=%u type=%u",
	      req->path, req->offset, req->kind, req->arg_ptr, req->arg_cnt,
	      req->elem_size, req->type_code);
	return 0;
}

static void probe_detach(struct drv_probe *it)
{
	p_uprobe_unreg_nosync(it->uprobe, &it->uc);
	/* sync 不能省：等 RCU 宽限期确认没有 handler 还在跑，否则紧接 kfree 是 UAF */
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
