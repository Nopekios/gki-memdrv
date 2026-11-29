/* drv_uapi.h — 内核/用户态共享 ABI（只放 POD，不放内核头）
 * 版本: 0.1  (基础驱动第一阶段)
 * 目标: 6.12.30-android16 (arm64, GKI, KCFI, MODVERSIONS)
 *
 * 设计约束
 *  - 所有结构体 8 字节对齐，显式填充，跨 32/64 位不变
 *  - ioctl 命令号带魔数，握手失败直接退
 *  - 单次读写上限 16 MiB，超出由用户态切片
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

#define DRV_MAGIC        0x4B52u          /* 'KR' */
#define DRV_ABI_VERSION  0x00010000u      /* 1.0.0 */
#define DRV_MAGIC_HANDSHAKE 0x1008A1C3u   /* CMD_PING 返回值 */
#define DRV_MEM_MAX      (16u * 1024u * 1024u)

/* ---------------- ioctl 命令 ---------------- */
#define DRV_CMD_PING        0x00   /* -> DRV_MAGIC_HANDSHAKE */
#define DRV_CMD_VERSION     0x01   /* -> drv_version */
#define DRV_CMD_READ        0x0B   /* drv_mem_req */
#define DRV_CMD_WRITE       0x0C   /* drv_mem_req */
#define DRV_CMD_MODULE_BASE 0x10   /* drv_base_req */
#define DRV_CMD_FIND_TASK   0x11   /* drv_task_req */
#define DRV_CMD_DUMP_VMAS   0x12   /* drv_vma_req */
#define DRV_CMD_READ_MULTI  0x13   /* drv_multi_req（批量指针读） */

/* ---------------- 结构 ---------------- */

/* 通用请求头：所有命令首字段布局一致，方便同一份路由代码 */
struct drv_mem_req {
	s32  pid;      /* 目标进程 */
	u32  size;     /* 读写长度（<= DRV_MEM_MAX） */
	u64  addr;     /* 目标 VA */
	u64  buf;      /* 用户态缓冲 VA */
	s64  result;   /* 返回：实际字节数 或 -errno */
};

struct drv_base_req {
	s32  pid;
	u32  pad;
	u64  name;     /* char* 用户态，模块名如 "libUE4.so" */
	u64  base;     /* 返回：vma_start */
	u64  vmsize;   /* 返回：该模块最大映射长度（粗略） */
	s64  result;
};

struct drv_task_req {
	u64  comm;     /* char* 用户态，进程名（/proc/<pid>/comm）或包名前缀 */
	u32  comm_len;
	s32  pid;      /* 返回 */
	s64  result;
};

struct drv_vma_req {
	s32  pid;
	u32  max;      /* 用户缓冲区能放多少条 */
	u64  buf;      /* 指向 struct drv_vma_entry[] */
	u32  count;    /* 返回条数 */
	u32  pad;
	s64  result;
};

struct drv_vma_entry {
	u64 start;
	u64 end;
	u64 flags;     /* VMA_* 位 */
	u64 offset;
	char name[64]; /* basename，匿名映射为 "anon" */
};

/* 批量读：一次 mm-lock 读 N 个地址，ESP 主路径 */
struct drv_multi_req {
	s32  pid;
	u32  count;
	u64  addrs;    /* u64 addrs[count] */
	u64  bufs;     /* u64 bufs[count]（每条目标缓冲） */
	u64  sizes;    /* u32 sizes[count] + 4 字节 pad/条 */
	s64  result;   /* 成功条数 */
};

struct drv_version {
	u32 abi;
	u32 page_size;
	u32 va_bits;
	u32 features;   /* bit0 RW, bit1 MULTI_READ, bit2 HWBP, bit3 PTEHOOK */
	u64 kallsyms_text; /* 调试用：_text 地址（kptr_restrict=2 时为 0） */
};

/* features 位 */
#define DRV_FEAT_RW        (1u << 0)
#define DRV_FEAT_MULTI     (1u << 1)
#define DRV_FEAT_HWBP      (1u << 2)
#define DRV_FEAT_PTEHOOK   (1u << 3)

/* VMA 标志（与内核 VM_* 对齐，用户态只看这几个） */
#define DRV_VM_READ    0x00000001u
#define DRV_VM_WRITE   0x00000002u
#define DRV_VM_EXEC    0x00000004u

/* ioctl 编码：内核侧用 _IOWR(DRV_MAGIC, cmd, struct)，用户态直接算 */
#define DRV_IOC(dir, cmd, type) \
	(0xC0000000u | ((u32)(type) << 16) | ((u32)(cmd) << 8) | (u32)(dir))
/* dir: 0=none 1=write 2=read 3=rw —— 这里全用 _IOWR 语义 */

#endif /* DRV_UAPI_H */
