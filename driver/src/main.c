// main.c - module lifecycle + device node registration
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/version.h>

#include "drv_uapi.h"
#include "drv_internal.h"

static struct miscdevice g_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = KCFG_DEV_NAME,
	.fops  = &drv_fops,
	.mode  = 0600,
};

static int __init drv_init(void)
{
	int ret;

	ret = misc_register(&g_misc);
	if (ret) {
		DLOGE("misc_register failed: %d", ret);
		return ret;
	}

#if KCFG_HIDE_MODULE
	drv_conceal_module();
#endif

	ret = drv_handshake_register();
	if (ret) {
		DLOGE("handshake register failed: %d", ret);
		misc_deregister(&g_misc);
		return ret;
	}

	/* uprobe API 靠 kprobe 解析，失败不阻断加载：
	   ESP 主路径不依赖它，只有陀螺仪通道会不可用 */
	ret = drv_uprobe_init();
	if (ret)
		DLOGE("uprobe unavailable (%d), gyro channel disabled", ret);

	DLOGI("loaded abi=%08x node=/dev/%s page=%lu va_bits=%d",
	      DRV_ABI_VERSION, KCFG_DEV_NAME, PAGE_SIZE,
	      (int)(VA_BITS));
	return 0;
}

static void __exit drv_exit(void)
{
	drv_uprobe_exit();
	drv_handshake_unregister();
#if KCFG_HIDE_MODULE
	drv_unconceal_module();
#endif
	misc_deregister(&g_misc);
	DLOGI("unloaded");
}

module_init(drv_init);
module_exit(drv_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("GKI memory driver scaffold");
MODULE_AUTHOR("nobody");
MODULE_VERSION("0.2.0");
