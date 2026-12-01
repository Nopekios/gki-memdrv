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
#define DRV_CMD_GYRO        0x20   /* 写陀螺仪输出；uprobe handler 读它 */
#define DRV_CMD_UPROBE      0x21   /* 绑定/解绑一个用户态函数探针 */
#define DRV_CMD_UPROBE_STAT 0x22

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

/* ---------------- 陀螺仪输出 ----------------
   结构只有 12 字节有效载荷，和参考实现的 sGyro{enable,x,y} 对齐。
   enable=0 时 handler 不写目标，等价于"停"——必须真写 0，
   因为陀螺仪输出是角速度，积分有残值，不归零视角会持续缓转。 */
struct drv_gyro {
	u32 enable;
	float x, y, z;
	/* 介入比例，整数百分比 0~100。
	   注意：内核模块禁止浮点运算（Kbuild 有 -mgeneral-regs-only），
	   handler 里做 x*blend 之类的运算会被编译成 fmaf/__lesf2 调用，
	   而这两个符号内核没导出，insmod 直接报 Unknown symbol。
	   所以这里用整数百分比 + 事件计数做「概率覆盖」：
	   每 100 个陀螺仪事件里，前 blend 个用我们的值覆盖，其余放行真实值。
	   效果上等价于按比例介入，且全程只有整数运算。 */
	u32 blend;
	u32 pad;
};

/* ---------------- 用户态函数探针 ----------------
   offset 是文件内偏移（不是虚拟地址）：uprobe_register(inode, offset, uc)。
   路径是绝对路径，内核用 kern_path 拿 inode，不受目标进程 SELinux 限制。 */
#define DRV_UPROBE_BIND    1
#define DRV_UPROBE_UNBIND  2

#define DRV_UPROBE_KIND_GYRO  1   /* 改事件里的 x/y */
#define DRV_UPROBE_KIND_COUNT 2   /* 只计数，不做修改（先验命中再动数据） */

/* 事件结构布局（ASensorEvent / sensors_event_t 同构）
 *   0x00 version  0x04 sensor  0x08 type  0x0C reserved0
 *   0x10 timestamp(int64)
 *   0x18 data[0..]  -> x / y / z
 */
#define DRV_EV_TYPE_OFF  0x08
#define DRV_EV_DATA_OFF  0x18
#define DRV_EV_SIZE      104
#define DRV_EV_TYPE_GYRO   4
#define DRV_EV_TYPE_GYROU  16
#define DRV_EV_TYPE_ACCEL  1

/* 同一个符号在不同版本/不同函数里参数位置不一样，所以不能写死。
 * 例：
 *   convertToSensorEvent(const Event&, sensors_event_t*)     -> ptr=x1, 单元素
 *   SensorEventQueue::write(this, tube, ASensorEvent*, count)-> ptr=x2, cnt=x3
 */
struct drv_uprobe_req {
	s32  op;             /* DRV_UPROBE_BIND / DRV_UPROBE_UNBIND */
	s32  kind;           /* DRV_UPROBE_KIND_* */
	u64  offset;         /* 目标符号在 .so 里的文件偏移 */
	char path[256];      /* 目标 .so 绝对路径 */
	u8   arg_ptr;        /* 事件数组指针所在寄存器 0..7 */
	u8   arg_cnt;        /* 元素个数所在寄存器 0..7；0xFF = 单元素 */
	u8   elem_size;      /* 元素跨度，0 = 104（ASensorEvent） */
	u8   type_code;      /* 只改这一种 type；0 = 陀螺仪(4/16)，1 = 加速度计，0xFF = 全部 */
	s64  result;
};

struct drv_uprobe_stat {
	u32 hits;            /* handler 命中次数 */
	u32 writes;          /* 实际改写次数 */
	u32 active;          /* 当前挂着的探针数 */
	u32 err;             /* 失败次数（路径/偏移/copy 失败） */
	u64 last_x0;         /* 最近一次命中时的 x0，用来核对参数布局 */
	u64 last_type;       /* 从事件里读到的 type 字段（4/16 = 陀螺仪） */
};

#define DRV_FEAT_RW      (1u << 0)
#define DRV_FEAT_MULTI   (1u << 1)
#define DRV_FEAT_HWBP    (1u << 2)
#define DRV_FEAT_PTEHOOK (1u << 3)
#define DRV_FEAT_SCAN    (1u << 4)
#define DRV_FEAT_GYRO    (1u << 5)
#define DRV_FEAT_UPROBE  (1u << 6)

#define DRV_VM_READ  0x1u
#define DRV_VM_WRITE 0x2u
#define DRV_VM_EXEC  0x4u

#endif /* DRV_UAPI_H */
