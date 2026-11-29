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

static int kd_reboot_pre(struct kprobe *p, struct pt_regs *regs)
{
	/* __arm64_sys_reboot(const struct pt_regs *regs) is the syscall wrapper:
	 * x0 holds a pointer to the syscall's own pt_regs, the real args live
	 * inside it. Reading regs->regs[0] directly compares an address against
	 * the magic and never matches. */
	struct pt_regs *sr = (struct pt_regs *)regs->regs[0];
	int magic1, magic2;
	int fd;
	static unsigned long seen_jiffies;
	static int seen_pid, seen_fd;

	/* arm64 内核栈是 vmalloc 出来的，virt_addr_valid() 对它会返回 false，
	 * 用内核地址高 16 位全 1 这个特征判断即可。 */
	if (!sr || ((unsigned long)sr >> 48) != 0xffffUL)
		return 0;

	magic1 = (int)sr->regs[0];
	magic2 = (int)sr->regs[1];

#if KCFG_VERBOSE_LOG
	pr_warn("[%s] reboot probe magic1=%x magic2=%x cmd=%lx\n",
		KCFG_DEV_NAME, magic1, magic2, (unsigned long)sr->regs[2]);
#endif
	if (magic1 != DRV_HANDSHAKE_MAGIC1 || magic2 != DRV_HANDSHAKE_MAGIC2)
		return 0;                 /* not ours: run the real syscall */

	/* arm64 syscall wrappers may be entered twice for one call; dedup */
	if (current->pid == seen_pid && time_before(jiffies, seen_jiffies + HZ)) {
		regs->regs[0] = (unsigned long)seen_fd;
		regs->pc = regs->regs[30];   /* return straight to invoke_syscall */
		return 1;
	}

	fd = anon_inode_getfd("kdx", &drv_fops, NULL, O_RDWR | O_CLOEXEC);
	seen_pid = current->pid;
	seen_fd = fd;
	seen_jiffies = jiffies;

	regs->regs[0] = (unsigned long)fd;
	regs->pc = regs->regs[30];        /* return straight to the caller */

	DLOGI("handshake pid=%d fd=%d", current->pid, fd);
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
