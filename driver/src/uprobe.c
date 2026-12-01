// uprobe.c — 用户态函数探针（陀螺仪落点）
//
// 为什么是 uprobe 而不是注入：
//   system_server 里 dlopen 一个 so 再 inline hook，会在目标进程的 /proc/pid/maps
//   留下非系统路径的可执行映射，而且 Arkari/PLT hook 改的正是 .text 前几个字节，
//   撞 libtersafe 的 inline_hook_opcode_dismatch。
//   uprobe 的代价是"内核在目标函数入口放一条 BRK"——目标那一条指令同样被改过，
//   所以落点必须选在游戏侧不会做 opcode 校验的函数上（见 docs/SECURITY-SURFACE.md §11.5）。
//
// 生命周期：bind 拿 inode → uprobe_register；unbind 时 uprobe_unregister + iput。
// iput 必须在 unregister 之后，否则 inode 可能先被回收。
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/uprobes.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/fs.h>
#include <linux/fcntl.h>
#include <linux/err.h>
#include <linux/path.h>
#include <linux/dcache.h>
#include <linux/errno.h>

#include "drv_uapi.h"
#include "drv_internal.h"

/* sensors_event_t 字段布局（AOSP 标准，上机必须核对）
 *   0x00 version(int32)  0x04 sensor(int32)  0x08 type(int32)  0x0C reserved0
 *   0x10 timestamp(int64)
 *   0x18 data[0..]  → gyro 的 x / y / z
 */
#define SEV_TYPE_OFF   0x08
#define SEV_DATA_OFF   0x18
#define SEV_TYPE_GYRO  4
#define SEV_TYPE_GYROU 16

struct drv_probe {
	struct uprobe_consumer uc;
	struct uprobe         *uprobe;   /* 6.12: register 返回的句柄，unregister 要它 */
	struct inode          *ino;
	u64                    offset;
	u32                    kind;
	struct list_head       node;
};

static LIST_HEAD(g_probes);
static DEFINE_MUTEX(g_probe_lock);
static struct drv_uprobe_stat g_stat;

static int probe_handler(struct uprobe_consumer *uc, struct pt_regs *regs)
{
	struct drv_probe *p = container_of(uc, struct drv_probe, uc);
	unsigned long evp = regs->regs[0];
	u32 type = 0;
	float xy[2];

	g_stat.hits++;
	g_stat.last_x0 = evp;

	/* 只计数探针：先验命中，不改数据。上机第一步就用它 */
	if (p->kind != DRV_UPROBE_KIND_GYRO)
		return 0;

	if (!evp) {
		g_stat.err++;
		return 0;
	}

	/* handler 跑在目标进程上下文里，但处于原子状态，只能用 nofault 版本 */
	if (copy_from_user_nofault(&type, (void __user *)(evp + SEV_TYPE_OFF), sizeof(type))) {
		g_stat.err++;
		return 0;
	}
	g_stat.last_type = type;

	if (type != SEV_TYPE_GYRO && type != SEV_TYPE_GYROU)
		return 0;

	if (!drv_gyro_snap(&xy[0], &xy[1]))
		return 0;

	if (copy_to_user_nofault((void __user *)(evp + SEV_DATA_OFF), xy, sizeof(xy))) {
		g_stat.err++;
		return 0;
	}

	g_stat.writes++;
	return 0;
}

static struct inode *probe_inode(const char *path)
{
	struct file *f;
	struct inode *ino;

	/* 用 filp_open，不用 kern_path：
	   kern_path 在 fs/namei.c 里没有 EXPORT_SYMBOL，GKI 模块拿不到；
	   filp_open 是导出的。顺带省掉 LOOKUP_FOLLOW 那套 flags。 */
	f = filp_open(path, O_RDONLY, 0);
	if (IS_ERR(f)) {
		DLOGE("uprobe: open failed %ld: %s", PTR_ERR(f), path);
		return NULL;
	}

	ino = igrab(file_inode(f));
	filp_close(f, NULL);

	if (!ino)
		DLOGE("uprobe: igrab failed: %s", path);
	return ino;
}

static long probe_bind(struct drv_uprobe_req *req)
{
	struct drv_probe *p;
	struct drv_probe *it;
	int ret;

	/* 先查重：同 inode + 同 offset 只允许一条，重复 register 会让内核建两份 */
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

	/* 6.12 的签名是 4 参：ref_ctr_offset 传 0（不用 USDT 引用计数），
	   返回 struct uprobe*，失败返回 ERR_PTR。 */
	p->uprobe = uprobe_register(p->ino, p->offset, 0, &p->uc);
	if (IS_ERR(p->uprobe)) {
		ret = PTR_ERR(p->uprobe);
		/* -ENOSYS = 内核没开 CONFIG_UPROBES；-EINVAL = 偏移不在可执行段 */
		DLOGE("uprobe_register failed: %d off=0x%llx", ret, req->offset);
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

		/* 6.12 没有 uprobe_unregister，拆成 nosync + sync 两步。
		   sync 必须调：它等 RCU 宽限期确认没有 handler 还在跑，
		   少了这句紧接着 iput/kfree 就是 UAF。 */
		uprobe_unregister_nosync(it->uprobe, &it->uc);
		uprobe_unregister_sync();
		iput(it->ino);
		kfree(it);

		mutex_lock(&g_probe_lock);
		g_stat.active--;
		n++;
	}
	mutex_unlock(&g_probe_lock);

	return n ? 0 : -ENOENT;
}

long drv_uprobe_ctl(struct drv_uprobe_req *req)
{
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

		/* 6.12 没有 uprobe_unregister，拆成 nosync + sync 两步。
		   sync 必须调：它等 RCU 宽限期确认没有 handler 还在跑，
		   少了这句紧接着 iput/kfree 就是 UAF。 */
		uprobe_unregister_nosync(it->uprobe, &it->uc);
		uprobe_unregister_sync();
		iput(it->ino);
		kfree(it);

		mutex_lock(&g_probe_lock);
		g_stat.active--;
	}
	mutex_unlock(&g_probe_lock);
}
