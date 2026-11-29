/* drv_uapi.h - kernel/userspace shared ABI (POD only)
 * ABI 1.1.0 - adds SCAN engine + reboot handshake
 */
#ifndef DRV_UAPI_H
#define DRV_UAPI_H

#ifdef __KERNEL__
#include <linux/types.h>
typedef __u8  u8;
typedef __u16 u16;
typedef __u32 u32;
typedef __u64 u64;
typedef __s32 s32;
typedef __s64 s64;
#else
#include <stdint.h>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
typedef int64_t  s64;
#endif

#define DRV_MAGIC            0x4B52u
#define DRV_ABI_VERSION      0x00010100u   /* 1.1.0 */
#define DRV_MAGIC_HANDSHAKE  0x1008A1C3u
#define DRV_MEM_MAX          (16u * 1024u * 1024u)

/* reboot() handshake: reboot(0x4B52, 0x1008A1C3, 0, 0) returns an fd */
#define DRV_HANDSHAKE_MAGIC1 0x4B52
#define DRV_HANDSHAKE_MAGIC2 0x1008A1C3

/* ---------------- ioctl commands ---------------- */
#define DRV_CMD_PING        0x00
#define DRV_CMD_VERSION     0x01
#define DRV_CMD_HS_STATS    0x02   /* reboot probe diagnostics */
#define DRV_CMD_READ        0x0B
#define DRV_CMD_WRITE       0x0C
#define DRV_CMD_MODULE_BASE 0x10
#define DRV_CMD_FIND_TASK   0x11
#define DRV_CMD_DUMP_VMAS   0x12
#define DRV_CMD_READ_MULTI  0x13
#define DRV_CMD_SCAN        0x14   /* batch walk + field extract (ESP main path) */

/* ---------------- structs ---------------- */
struct drv_mem_req {
	s32  pid;
	u32  size;
	u64  addr;
	u64  buf;
	s64  result;
};

struct drv_base_req {
	s32  pid;
	u32  pad;
	u64  name;
	u64  base;
	u64  vmsize;
	s64  result;
};

struct drv_task_req {
	u64  comm;
	u32  comm_len;
	s32  pid;
	s64  result;
};

struct drv_vma_req {
	s32  pid;
	u32  max;
	u64  buf;
	u32  count;
	u32  pad;
	s64  result;
};

struct drv_vma_entry {
	u64 start;
	u64 end;
	u64 flags;
	u64 offset;
	char name[64];
};

struct drv_multi_req {
	s32  pid;
	u32  count;
	u64  addrs;
	u64  bufs;
	u64  sizes;
	s64  result;
};

/* one field to pull from each scanned object */
struct drv_field {
	u32 off;
	u32 size;      /* 1,2,4,8,12,16,... <= 64 */
	u32 tag;       /* echoed back, free for caller */
	u32 pad;
};

/* SCAN: walk TArray<void*> at `array`, deref each element, extract fields.
 * out layout per element: [u64 obj_ptr][field0 bytes][field1 bytes]...
 * elem_size is computed by the driver and written back.
 */
struct drv_scan_req {
	s32  pid;
	u32  max;          /* max elements, <= 4096 */
	u64  array;        /* address of TArray header {void* data; int32 num, max} */
	u32  field_count;  /* <= 32 */
	u32  elem_size;    /* out: bytes per element */
	u64  fields;       /* struct drv_field[field_count] */
	u64  out;          /* user buffer, max * elem_size */
	u32  count;        /* out: elements written */
	u32  pad;
	s64  result;       /* out: fields successfully read */
};

struct drv_hs_stats {
	u32 hits;        /* how many times the kprobe pre_handler ran */
	u32 accepted;    /* how many passed the magic check */
	u64 last_x0;
	u64 last_x1;
	u64 last_x2;
	s64 last_fd;
};

struct drv_version {
	u32 abi;
	u32 page_size;
	u32 va_bits;
	u32 features;
	u64 kallsyms_text;
};

#define DRV_FEAT_RW      (1u << 0)
#define DRV_FEAT_MULTI   (1u << 1)
#define DRV_FEAT_HWBP    (1u << 2)
#define DRV_FEAT_PTEHOOK (1u << 3)
#define DRV_FEAT_SCAN    (1u << 4)

#define DRV_VM_READ  0x1u
#define DRV_VM_WRITE 0x2u
#define DRV_VM_EXEC  0x4u

#endif /* DRV_UAPI_H */
