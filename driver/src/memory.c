// memory.c — 跨进程内存读写（AArch64 4 级页表 + 大页 + pfn 校验）
// 适配: 6.12.30-android16 / CONFIG_ARM64_VA_BITS=39 / 4K 页 / STRICT_KERNEL_RWX
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/pid.h>
#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/highmem.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/pgtable.h>
#include <linux/io.h>
#include <asm/pgtable.h>
#include <asm/memory.h>

#include "drv_uapi.h"
#include "drv_internal.h"

#define PHY_ADDR_MASK   0x0000FFFFFFFFF000ULL

/* ---------- 取 task / mm ---------- */
struct task_struct *drv_get_task(pid_t pid)
{
	struct task_struct *t;
	struct pid *p = find_get_pid(pid);

	if (!p)
		return NULL;
	t = pid_task(p, PIDTYPE_PID);
	/* pid 引用由调用者通过 drv_put_task 释放 */
	if (!t) {
		put_pid(p);
		return NULL;
	}
	return t;
}

void drv_put_task(struct task_struct *t)
{
	struct pid *p;

	if (!t)
		return;
	p = task_pid(t);
	if (p)
		put_pid(p);
}

/* ---------- 页表遍历 ---------- */
u64 drv_walk(struct mm_struct *mm, u64 va)
{
	pgd_t *pgd;
	p4d_t *p4d;
	pud_t *pud;
	pmd_t *pmd;
	pte_t *pte;
	u64 val;

	pgd = pgd_offset(mm, va);
	if (pgd_none(*pgd) || pgd_bad(*pgd))
		return 0;

	p4d = p4d_offset(pgd, va);
	if (p4d_none(*p4d) || p4d_bad(*p4d))
		return 0;

	pud = pud_offset(p4d, va);
	if (pud_none(*pud))
		return 0;
	val = pud_val(*pud);
	/* 1 GiB block (PUD 级大页) */
	if ((val & 0x3ULL) == 0x1ULL)
		return (val & PHY_ADDR_MASK & ~((1ULL << 30) - 1)) | (va & ((1ULL << 30) - 1));

	pmd = pmd_offset(pud, va);
	if (pmd_none(*pmd))
		return 0;
	val = pmd_val(*pmd);
	/* 2 MiB block */
	if ((val & 0x3ULL) == 0x1ULL)
		return (val & PHY_ADDR_MASK & ~((1ULL << 21) - 1)) | (va & ((1ULL << 21) - 1));

	pte = pte_offset_kernel(pmd, va);
	if (!pte || pte_none(*pte))
		return 0;
	val = pte_val(*pte);
	if (!(val & 0x3ULL))
		return 0;                       /* invalid */
	return (val & PHY_ADDR_MASK) | (va & (PAGE_SIZE - 1));
}

static void *drv_phys_to_kva(u64 pa)
{
	u64 pfn = pa >> PAGE_SHIFT;

	if (!pfn_valid(pfn))
		return NULL;
	return __va(pa & PHY_ADDR_MASK) + (pa & (PAGE_SIZE - 1));
}

/* ---------- 读 ---------- */
long drv_read_mem(pid_t pid, u64 va, void __user *dst, u32 size)
{
	struct task_struct *task;
	struct mm_struct *mm;
	u64 done = 0;
	u8 kbuf[512];

	if (!size || size > DRV_MEM_MAX)
		return -EINVAL;
	if (va + size < va)
		return -EINVAL;

	task = drv_get_task(pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		drv_put_task(task);
		return -EINVAL;
	}

	/* trylock：游戏占着 mmap 写锁时不要等，直接让用户态跳过这次采样 */
	if (!mmap_read_trylock(mm)) {
		mmput(mm);
		drv_put_task(task);
		return -EAGAIN;
	}
	while (done < size) {
		u64 cur = va + done;
		u64 pa = drv_walk(mm, cur);
		u32 chunk = min_t(u32, sizeof(kbuf), (u32)(size - done));
		void *kva;

		chunk = min_t(u32, chunk, PAGE_SIZE - (u32)(cur & (PAGE_SIZE - 1)));

		if (!pa) {
			mmap_read_unlock(mm);
			mmput(mm);
			drv_put_task(task);
			return done ? (long)done : -EFAULT;
		}
		kva = drv_phys_to_kva(pa);
		if (!kva) {
			mmap_read_unlock(mm);
			mmput(mm);
			drv_put_task(task);
			return done ? (long)done : -EFAULT;
		}
		memcpy(kbuf, kva, chunk);
		if (copy_to_user((u8 __user *)dst + done, kbuf, chunk)) {
			mmap_read_unlock(mm);
			mmput(mm);
			drv_put_task(task);
			return done ? (long)done : -EFAULT;
		}
		done += chunk;
	}
	mmap_read_unlock(mm);
	mmput(mm);
	drv_put_task(task);
	return (long)done;
}

/* ---------- 写 ----------
 * 只对「可写 VMA」放行；页表项本身不检查 AP 位（线性映射是只读的，
 * 直接写会触发内核 page fault），因此写前先确认 vma 带 VM_WRITE。
 * 代码段 patch 走 PTE 改属性通道（第二阶段 ptehook.c）。
 */
static bool drv_vma_writable(struct mm_struct *mm, u64 va)
{
	struct vm_area_struct *vma;

	VMA_ITERATOR(vmi, mm, va);
	vma = vma_find(&vmi, va + 1);
	if (!vma)
		return false;
	if (va < vma->vm_start || va >= vma->vm_end)
		return false;
	if (!(vma->vm_flags & VM_WRITE))
		return false;
	if (vma->vm_flags & VM_IO)     /* MMIO 不要碰 */
		return false;
	return true;
}

long drv_write_mem(pid_t pid, u64 va, const void __user *src, u32 size)
{
	struct task_struct *task;
	struct mm_struct *mm;
	u64 done = 0;
	u8 kbuf[512];

	if (!size || size > DRV_MEM_MAX)
		return -EINVAL;
	if (va + size < va)
		return -EINVAL;

	task = drv_get_task(pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		drv_put_task(task);
		return -EINVAL;
	}

	/* trylock：游戏占着 mmap 写锁时不要等，直接让用户态跳过这次采样 */
	if (!mmap_read_trylock(mm)) {
		mmput(mm);
		drv_put_task(task);
		return -EAGAIN;
	}
	while (done < size) {
		u64 cur = va + done;
		u64 pa = drv_walk(mm, cur);
		u32 chunk = min_t(u32, sizeof(kbuf), (u32)(size - done));
		void *kva;

		chunk = min_t(u32, chunk, PAGE_SIZE - (u32)(cur & (PAGE_SIZE - 1)));

		if (!pa || !drv_vma_writable(mm, cur)) {
			mmap_read_unlock(mm);
			mmput(mm);
			drv_put_task(task);
			return done ? (long)done : -EPERM;
		}
		kva = drv_phys_to_kva(pa);
		if (!kva) {
			mmap_read_unlock(mm);
			mmput(mm);
			drv_put_task(task);
			return done ? (long)done : -EFAULT;
		}
		if (copy_from_user(kbuf, (const u8 __user *)src + done, chunk)) {
			mmap_read_unlock(mm);
			mmput(mm);
			drv_put_task(task);
			return done ? (long)done : -EFAULT;
		}
		memcpy(kva, kbuf, chunk);
		done += chunk;
	}
	mmap_read_unlock(mm);
	mmput(mm);
	drv_put_task(task);
	return (long)done;
}

/* ---------- 批量读（ESP 主路径：一次锁、N 个地址） ---------- */
long drv_read_multi(pid_t pid, const u64 __user *addrs, const u64 __user *bufs,
		    const u32 __user *sizes, u32 count, u32 *ok_count)
{
	struct task_struct *task;
	struct mm_struct *mm;
	u32 i;
	long ok = 0;

	if (!count || count > 1024)
		return -EINVAL;

	task = drv_get_task(pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		drv_put_task(task);
		return -EINVAL;
	}

	*ok_count = 0;
	if (!mmap_read_trylock(mm)) {
		mmput(mm);
		drv_put_task(task);
		return -EAGAIN;
	}
	for (i = 0; i < count; i++) {
		u64 a, b;
		u32 sz;

		if (get_user(a, addrs + i) || get_user(b, bufs + i) ||
		    get_user(sz, sizes + i))
			break;
		if (!sz || sz > 4096)
			continue;

		/* 小尺寸逐字节拷贝（512B 栈缓冲足够 ESP 字段） */
		{
			u8 kbuf[512];
			u64 pa = drv_walk(mm, a);
			void *kva;
			u32 chunk = min_t(u32, sz, sizeof(kbuf));

			if (!pa)
				continue;
			kva = drv_phys_to_kva(pa);
			if (!kva)
				continue;
			memcpy(kbuf, kva, chunk);
			if (copy_to_user((u8 __user *)b, kbuf, chunk))
				continue;
			ok++;
		}
	}
	mmap_read_unlock(mm);
	mmput(mm);
	drv_put_task(task);

	*ok_count = (u32)ok;
	return ok;
}
