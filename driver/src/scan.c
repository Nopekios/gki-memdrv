// scan.c - batch walk + field extraction. One ioctl returns the whole
// entity table so the overlay can keep 60fps without per-field round trips.
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/pgtable.h>
#include <linux/string.h>
#include <asm/memory.h>

#include "drv_uapi.h"
#include "drv_internal.h"

#define SCAN_MAX_ELEMS   4096u
#define SCAN_MAX_FIELDS  32u
#define SCAN_MAX_BYTES   (8u * 1024u * 1024u)
#define SCAN_MAX_FIELD_SZ 64u

/* read n bytes from target VA into dst, caller holds mmap_read_lock */
static int read_kva(struct mm_struct *mm, u64 va, void *dst, u32 n)
{
	u32 done = 0;

	while (done < n) {
		u64 cur = va + done;
		u64 pa;
		u32 chunk;
		void *kva;

		chunk = min_t(u32, n - done, PAGE_SIZE - (u32)(cur & (PAGE_SIZE - 1)));
		pa = drv_walk(mm, cur);
		if (!pa)
			return -EFAULT;
		if (!pfn_valid(pa >> PAGE_SHIFT))
			return -EFAULT;

		kva = (void *)__va(pa & PAGE_MASK) + (pa & ~PAGE_MASK);
		memcpy((u8 *)dst + done, kva, chunk);
		done += chunk;
	}
	return 0;
}

long drv_scan(struct drv_scan_req *r)
{
	struct task_struct *task;
	struct mm_struct *mm;
	struct drv_field *fields = NULL;
	u8 *kbuf = NULL;
	struct { u64 data; s32 num; s32 max; } hdr;
	u32 i, j, elem_sz = 8, num, count = 0;
	u64 skip = 0;
	long ok = 0;
	int ret = 0;

	if (!r->max || r->max > SCAN_MAX_ELEMS)
		return -EINVAL;
	if (!r->field_count || r->field_count > SCAN_MAX_FIELDS)
		return -EINVAL;

	fields = kmalloc_array(r->field_count, sizeof(*fields), GFP_KERNEL);
	if (!fields)
		return -ENOMEM;
	if (copy_from_user(fields, (void __user *)r->fields,
			   r->field_count * sizeof(*fields))) {
		kfree(fields);
		return -EFAULT;
	}
	for (i = 0; i < r->field_count; i++) {
		if (fields[i].size > SCAN_MAX_FIELD_SZ) {
			kfree(fields);
			return -EINVAL;
		}
		elem_sz += fields[i].size;
	}

	if ((u64)r->max * elem_sz > SCAN_MAX_BYTES) {
		kfree(fields);
		return -E2BIG;
	}

	task = drv_get_task(r->pid);
	if (!task) {
		kfree(fields);
		return -ESRCH;
	}
	mm = get_task_mm(task);
	if (!mm) {
		drv_put_task(task);
		kfree(fields);
		return -EINVAL;
	}

	kbuf = kmalloc((size_t)r->max * elem_sz, GFP_KERNEL);
	if (kbuf)
		memset(kbuf, 0, (size_t)r->max * elem_sz);
	if (!kbuf) {
		mmput(mm);
		drv_put_task(task);
		kfree(fields);
		return -ENOMEM;
	}

	if (!mmap_read_trylock(mm)) {
		mmput(mm);
		drv_put_task(task);
		kfree(kbuf);
		kfree(fields);
		return -EAGAIN;
	}

	memset(&hdr, 0, sizeof(hdr));
	if (read_kva(mm, r->array, &hdr, sizeof(hdr)) || !hdr.data || hdr.num <= 0) {
		ret = -EFAULT;
		goto out;
	}

	num = (u32)hdr.num;
	if (num > r->max)
		num = r->max;

	for (i = 0; i < num; i++) {
		u8 *dst = kbuf + (size_t)i * elem_sz;
		u64 obj = 0;
		u32 acc = 8;

		if (read_kva(mm, hdr.data + (u64)i * 8, &obj, 8)) {
			skip++;
			continue;
		}
		memcpy(dst, &obj, 8);
		if (!obj)
			continue;

		for (j = 0; j < r->field_count; j++) {
			if (!fields[j].size)
				continue;
			if (!read_kva(mm, obj + fields[j].off, dst + acc, fields[j].size))
				ok++;
			acc += fields[j].size;
		}
		count++;
	}

out:
	mmap_read_unlock(mm);
	mmput(mm);
	drv_put_task(task);

	if (!ret) {
		if (count && copy_to_user((void __user *)r->out, kbuf,
					  (size_t)count * elem_sz))
			ret = -EFAULT;
		r->elem_size = elem_sz;
		r->count = count;
	}

	kfree(kbuf);
	kfree(fields);
	return ret ? ret : ok;
}
