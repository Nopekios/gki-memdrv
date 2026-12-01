// comm.c — ioctl 路由
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/ioctl.h>
#include <asm/page.h>

#include "drv_uapi.h"
#include "drv_internal.h"

static int drv_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int drv_release(struct inode *inode, struct file *file)
{
	return 0;
}

static long drv_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;

	switch (cmd) {
	case DRV_CMD_PING:
		return DRV_MAGIC_HANDSHAKE;

	case DRV_CMD_HS_STATS: {
		struct drv_hs_stats s = *drv_hs_get();

		if (copy_to_user(uarg, &s, sizeof(s)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_VERSION: {
		struct drv_version v;

		memset(&v, 0, sizeof(v));
		v.abi       = DRV_ABI_VERSION;
		v.page_size = PAGE_SIZE;
		v.va_bits   = VA_BITS;
		v.features  = DRV_FEAT_RW | DRV_FEAT_MULTI | DRV_FEAT_SCAN |
			      DRV_FEAT_GYRO | DRV_FEAT_UPROBE;
		v.kallsyms_text = 0;
		if (copy_to_user(uarg, &v, sizeof(v)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_READ: {
		struct drv_mem_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.result = drv_read_mem(r.pid, r.addr, (void __user *)r.buf, r.size);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_WRITE: {
		struct drv_mem_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.result = drv_write_mem(r.pid, r.addr, (const void __user *)r.buf, r.size);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_MODULE_BASE: {
		struct drv_base_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.result = drv_module_base(r.pid, (const char __user *)r.name,
					   &r.base, &r.vmsize);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_FIND_TASK: {
		struct drv_task_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.result = drv_find_task((const char __user *)r.comm, r.comm_len, &r.pid);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_DUMP_VMAS: {
		struct drv_vma_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.result = drv_dump_vmas(r.pid, (void __user *)r.buf, r.max, &r.count);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_READ_MULTI: {
		struct drv_multi_req r;
		u32 ok = 0;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		/* addrs / bufs / sizes 由用户态提供三块连续数组 */
		r.result = drv_read_multi(r.pid, (const u64 __user *)r.addrs,
					  (const u64 __user *)r.bufs,
					  (const u32 __user *)r.sizes, r.count, &ok);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_SCAN: {
		struct drv_scan_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.result = drv_scan(&r);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_GYRO: {
		struct drv_gyro g;

		if (copy_from_user(&g, uarg, sizeof(g)))
			return -EFAULT;
		drv_gyro_set(&g);
		return 0;
	}

	case DRV_CMD_UPROBE: {
		struct drv_uprobe_req r;

		if (copy_from_user(&r, uarg, sizeof(r)))
			return -EFAULT;
		r.path[sizeof(r.path) - 1] = '\0';
		r.result = drv_uprobe_ctl(&r);
		if (copy_to_user(uarg, &r, sizeof(r)))
			return -EFAULT;
		return 0;
	}

	case DRV_CMD_UPROBE_STAT: {
		struct drv_uprobe_stat s = *drv_uprobe_stat();

		if (copy_to_user(uarg, &s, sizeof(s)))
			return -EFAULT;
		return 0;
	}

	default:
		return -ENOTTY;
	}
}

const struct file_operations drv_fops = {
	.owner          = THIS_MODULE,
	.open           = drv_open,
	.release        = drv_release,
	.unlocked_ioctl = drv_ioctl,
	.compat_ioctl   = drv_ioctl,
};
