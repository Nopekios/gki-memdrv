// gyro.c — 陀螺仪输出状态
//
// 两端：ioctl 写（进程上下文，可睡）、uprobe handler 读（原子上下文，不可睡）。
// 所以只能 spinlock，不能用 mutex——handler 里 mutex_lock 会直接 BUG。
//
// 只有 12 字节有效载荷。别往这里塞智能逻辑：生成什么角速度是用户态的事，
// 驱动只负责"把这个数交给 sensor 链路"。
#include <linux/spinlock.h>
#include <linux/atomic.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "drv_uapi.h"
#include "drv_internal.h"

static DEFINE_SPINLOCK(g_gyro_lock);
static struct drv_gyro g_gyro;

/* 写入计数：用户态可以对比"发了多少次 / 命中了多少次"判断链路是否通 */
static atomic64_t g_gyro_wr = ATOMIC64_INIT(0);

void drv_gyro_set(const struct drv_gyro *in)
{
	unsigned long flags;

	spin_lock_irqsave(&g_gyro_lock, flags);
	g_gyro.enable = in->enable;
	g_gyro.x = in->x;
	g_gyro.y = in->y;
	g_gyro.z = in->z;
	g_gyro.blend = in->blend;
	spin_unlock_irqrestore(&g_gyro_lock, flags);

	atomic64_inc(&g_gyro_wr);
}

/* handler 侧：返回 1 表示"现在有输出要写"，0 表示放真实数据过去。
   注意 enable=1 但 x/y 都是 0 也是合法状态——那是"主动写 0 停住"，
   和 enable=0（完全不介入）是两件事。 */
int drv_gyro_snap(float *x, float *y, float *blend)
{
	unsigned long flags;
	int on;

	spin_lock_irqsave(&g_gyro_lock, flags);
	on = g_gyro.enable ? 1 : 0;
	*x = g_gyro.x;
	*y = g_gyro.y;
	*blend = g_gyro.blend;
	spin_unlock_irqrestore(&g_gyro_lock, flags);

	/* blend<=0 等于不介入，直接告诉调用方跳过，省掉一次读改写 */
	if (on && *blend <= 0.f)
		on = 0;
	return on;
}

s64 drv_gyro_writes(void)
{
	return atomic64_read(&g_gyro_wr);
}
