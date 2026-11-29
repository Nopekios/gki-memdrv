// base_enum.c — 模块基址 / 进程查找 / VMA 枚举
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/sched/task.h>
#include <linux/pid.h>
#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/fs.h>
#include <linux/dcache.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/pgtable.h>
#include <asm/memory.h>

#include "drv_uapi.h"
#include "drv_internal.h"

#define DRV_PATH_MAX 256

/* 取 vma 背后文件名的 basename，匿名映射返回 "anon" */
static void vma_name(struct vm_area_struct *vma, char *out, size_t outlen)
{
	char *path = NULL;
	char *buf;
	char *p;

	strscpy(out, "anon", outlen);
	if (!vma->vm_file)
		return;

	buf = kmalloc(DRV_PATH_MAX, GFP_KERNEL);
	if (!buf)
		return;

	path = d_path(&vma->vm_file->f_path, buf, DRV_PATH_MAX);
	if (!IS_ERR(path)) {
		p = strrchr(path, '/');
		strscpy(out, p ? p + 1 : path, outlen);
	}
	kfree(buf);
}

/* 模块基址：同名 vma 取最小 vm_start，长度取 (最大 vm_end - 最小 vm_start) */
long drv_module_base(pid_t pid, const char __user *uname, u64 *base, u64 *vmsize)
{
	struct task_struct *task;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	char name[64];
	char cur[128];
	u64 lo = 0, hi = 0;

	if (copy_from_user(name, uname, sizeof(name)))
		return -EFAULT;
	name[sizeof(name) - 1] = '\0';

	task = drv_get_task(pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		drv_put_task(task);
		return -EINVAL;
	}

	if (!mmap_read_trylock(mm)) {
		mmput(mm);
		drv_put_task(task);
		return -EAGAIN;
	}
	{
		VMA_ITERATOR(vmi, mm, 0);

		for_each_vma(vmi, vma) {
			vma_name(vma, cur, sizeof(cur));
			if (strcmp(cur, name) != 0)
				continue;
			if (!lo || vma->vm_start < lo)
				lo = vma->vm_start;
			if (vma->vm_end > hi)
				hi = vma->vm_end;
		}
	}
	mmap_read_unlock(mm);
	mmput(mm);
	drv_put_task(task);

	if (!lo)
		return -ENOENT;
	*base = lo;
	if (vmsize)
		*vmsize = hi - lo;
	return 0;
}


/* 直接走页表读 argv[0]。get_cmdline 不在 GKI 导出符号表里，只能自己来。 */
static int read_argv0(struct mm_struct *mm, char *out, int max)
{
	u64 va = mm->arg_start;
	u64 pa;
	char *kva;
	int i;

	if (!va || max <= 1)
		return 0;

	pa = drv_walk(mm, va);
	if (!pa)
		return 0;
	if (!pfn_valid(pa >> PAGE_SHIFT))
		return 0;

	kva = (char *)__va(pa & PAGE_MASK) + (pa & ~PAGE_MASK);
	for (i = 0; i < max - 1; i++) {
		char c = kva[i];

		out[i] = c;
		if (!c)
			break;
		if (((va + i + 1) & (PAGE_SIZE - 1)) == 0)
			break;
	}
	out[i] = '\0';
	return i;
}

/* 进程查找：先比 comm，再比 cmdline（和平精英 comm 是 MainThread-UE4） */
long drv_find_task(const char __user *ucomm, u32 len, pid_t *out_pid)
{
	struct task_struct *p;
	char want[64];
	char buf[256];
	int found = 0;

	if (!len || len >= sizeof(want))
		return -EINVAL;
	if (copy_from_user(want, ucomm, len))
		return -EFAULT;
	want[len] = '\0';

	rcu_read_lock();
	for_each_process(p) {
		if (!p->mm)
			continue;
		if (strstr(p->comm, want)) {
			found = p->pid;
			break;
		}
		/* cmdline 匹配（包名场景）：get_cmdline 被 GKI 裁剪，自己走页表读 argv[0] */
		{
			struct mm_struct *mm = get_task_mm(p);

			if (mm) {
				memset(buf, 0, sizeof(buf));
				if (read_argv0(mm, buf, sizeof(buf) - 1) > 0 &&
				    strstr(buf, want)) {
					mmput(mm);
					found = p->pid;
					break;
				}
				mmput(mm);
			}
		}
	}
	rcu_read_unlock();

	if (!found)
		return -ESRCH;
	*out_pid = found;
	return 0;
}

/* VMA 枚举（调试 / 找模块 / 找匿名大块） */
long drv_dump_vmas(pid_t pid, void __user *ubuf, u32 max, u32 *count)
{
	struct task_struct *task;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	struct drv_vma_entry ent;
	u32 n = 0;

	if (!max || max > 8192)
		return -EINVAL;

	task = drv_get_task(pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		drv_put_task(task);
		return -EINVAL;
	}

	if (!mmap_read_trylock(mm)) {
		mmput(mm);
		drv_put_task(task);
		return -EAGAIN;
	}
	{
		VMA_ITERATOR(vmi, mm, 0);

		for_each_vma(vmi, vma) {
			if (n >= max)
				break;
			memset(&ent, 0, sizeof(ent));
			ent.start  = vma->vm_start;
			ent.end    = vma->vm_end;
			ent.offset = vma->vm_pgoff << PAGE_SHIFT;
			if (vma->vm_flags & VM_READ)
				ent.flags |= DRV_VM_READ;
			if (vma->vm_flags & VM_WRITE)
				ent.flags |= DRV_VM_WRITE;
			if (vma->vm_flags & VM_EXEC)
				ent.flags |= DRV_VM_EXEC;
			vma_name(vma, ent.name, sizeof(ent.name));

			if (copy_to_user((struct drv_vma_entry __user *)ubuf + n,
					 &ent, sizeof(ent))) {
				mmap_read_unlock(mm);
				mmput(mm);
				drv_put_task(task);
				return -EFAULT;
			}
			n++;
		}
	}
	mmap_read_unlock(mm);
	mmput(mm);
	drv_put_task(task);

	*count = n;
	return n;
}
