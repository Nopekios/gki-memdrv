// handshake.c - obtain a driver fd through a magic reboot() call.
// No /dev node, no /proc/misc entry: the fd is created by an inode-less
// anonymous file inside the kprobe pre-handler.
#include <linux/module.h>
#include <linux/kprobes.h>
#include <linux/fs.h>
#include <linux/anon_inodes.h>
#include <linux/ptrace.h>
#include <linux/uaccess.h>
#include <linux/jiffies.h>
#include <linux/fcntl.h>

#include "drv_uapi.h"
#include "drv_internal.h"

static struct kprobe g_reboot_kp = {
	.symbol_name = "__arm64_sys_reboot",
};

struct drv_hs_stats g_hs = { 0 };

static int kd_reboot_pre(struct kprobe *p, struct pt_regs *regs)
{
	unsigned long x0 = regs->regs[0], x1 = regs->regs[1];
	int magic1 = -1, magic2 = -1;
	int fd;
	static unsigned long seen_jiffies;
	static int seen_pid, seen_fd;

	g_hs.hits++;
	g_hs.last_x0 = x0;
	g_hs.last_x1 = x1;
	g_hs.last_x2 = (unsigned long)regs->regs[2];

	/* entry log first: proves the probe fires at all */
	pr_warn("[%s] reboot kprobe x0=%lx x1=%lx x2=%lx lr=%lx\n",
		KCFG_DEV_NAME, x0, x1, (unsigned long)regs->regs[2],
		(unsigned long)regs->regs[30]);

	/* layout A: args already flattened into x0..x3 */
	if ((int)x0 == DRV_HANDSHAKE_MAGIC1 && (int)x1 == DRV_HANDSHAKE_MAGIC2) {
		magic1 = (int)x0;
		magic2 = (int)x1;
	/* layout B: x0 is a pt_regs pointer (syscall wrapper signature) */
	} else if ((x0 >> 48) == 0xffffUL) {
		struct pt_regs *sr = (struct pt_regs *)x0;

		magic1 = (int)sr->regs[0];
		magic2 = (int)sr->regs[1];
		pr_warn("[%s] reboot via pt_regs magic1=%x magic2=%x\n",
			KCFG_DEV_NAME, magic1, magic2);
	} else {
		return 0;
	}

	if (magic1 != DRV_HANDSHAKE_MAGIC1 || magic2 != DRV_HANDSHAKE_MAGIC2)
		return 0;

	/* arm64 syscall wrappers may be entered twice per call; dedup */
	if (current->pid == seen_pid && time_before(jiffies, seen_jiffies + HZ)) {
		regs->regs[0] = (unsigned long)seen_fd;
		regs->pc = regs->regs[30];
		return 1;
	}

	g_hs.accepted++;
	fd = anon_inode_getfd("kdx", &drv_fops, NULL, O_RDWR | O_CLOEXEC);
	g_hs.last_fd = fd;
	seen_pid = current->pid;
	seen_fd = fd;
	seen_jiffies = jiffies;

	regs->regs[0] = (unsigned long)fd;
	regs->pc = regs->regs[30];        /* return straight to invoke_syscall */

	pr_warn("[%s] handshake pid=%d fd=%d\n", KCFG_DEV_NAME, current->pid, fd);
	return 1;
}

int drv_handshake_register(void)
{
	int r = register_kprobe(&g_reboot_kp);

	if (r) {
		DLOGE("register_kprobe(__arm64_sys_reboot) failed: %d", r);
		return r;
	}
	DLOGI("reboot handshake armed");
	return 0;
}

void drv_handshake_unregister(void)
{
	unregister_kprobe(&g_reboot_kp);
}

/* exposed through DRV_CMD_HS_STATS for headless diagnosis */
struct drv_hs_stats *drv_hs_get(void)
{
	return &g_hs;
}
