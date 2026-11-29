// drvctl.c — 用户态验证客户端（arm64-v8a，静态链接）
// 用法:
//   drvctl info
//   drvctl find <comm子串>
//   drvctl base <pid> <模块名>
//   drvctl read <pid> <addr> <size>
//   drvctl write <pid> <addr> <hexbytes>
//   drvctl vmas <pid> [max]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
/* SYS_REBOOT_COMPAT: bionic exposes __NR_reboot, glibc exposes SYS_reboot */
#ifdef SYS_reboot
#define SYS_REBOOT_COMPAT SYS_reboot
#else
#define SYS_REBOOT_COMPAT __NR_reboot
#endif

#include "drv_uapi.h"

#ifndef DRV_DEV_PATH
#define DRV_DEV_PATH "/dev/kd_7f3a91c2"
#endif

static int fd = -1;

static void die(const char *msg)
{
	fprintf(stderr, "[-] %s: %s\n", msg, strerror(errno));
	exit(1);
}

static int drv_open_checked(void)
{
	long magic, r;

	/* path 1: reboot() magic handshake -> fd with no /dev node */
	r = syscall(SYS_REBOOT_COMPAT, DRV_HANDSHAKE_MAGIC1, DRV_HANDSHAKE_MAGIC2, 0, 0);
	if (getenv("DRV_DEBUG"))
		fprintf(stderr, "[dbg] reboot() -> %ld errno=%d\n", r, errno);
	if (r >= 0 && r < 65536) {
		int f = (int)r;

		magic = ioctl(f, DRV_CMD_PING, 0);
		if (magic == (long)DRV_MAGIC_HANDSHAKE) {
			fd = f;
			printf("[+] handshake via reboot() fd=%d (0x%x)\n", f, DRV_MAGIC_HANDSHAKE);
			return 0;
		}
		close(f);
	}

	/* path 2: legacy /dev node */
	fd = open(DRV_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "[-] open %s failed: %s\n", DRV_DEV_PATH, strerror(errno));
		return -1;
	}
	magic = ioctl(fd, DRV_CMD_PING, 0);
	if (magic != (long)DRV_MAGIC_HANDSHAKE) {
		fprintf(stderr, "[-] handshake mismatch: 0x%lx (want 0x%x)\n",
			magic, DRV_MAGIC_HANDSHAKE);
		close(fd);
		fd = -1;
		return -1;
	}
	printf("[+] handshake via /dev (0x%x)\n", DRV_MAGIC_HANDSHAKE);
	return 0;
}

static int cmd_info(void)
{
	struct drv_version v;

	memset(&v, 0, sizeof(v));
	if (ioctl(fd, DRV_CMD_VERSION, &v) < 0)
		die("VERSION");
	printf("abi        : 0x%08x\n", v.abi);
	printf("page_size  : %u\n", v.page_size);
	printf("va_bits    : %u\n", v.va_bits);
	printf("features   : 0x%x  (RW=%d MULTI=%d HWBP=%d PTEHOOK=%d)\n",
	       v.features,
	       !!(v.features & DRV_FEAT_RW), !!(v.features & DRV_FEAT_MULTI),
	       !!(v.features & DRV_FEAT_HWBP), !!(v.features & DRV_FEAT_PTEHOOK));
	return 0;
}

static int cmd_find(const char *needle)
{
	struct drv_task_req r;

	memset(&r, 0, sizeof(r));
	r.comm = (u64)(uintptr_t)needle;
	r.comm_len = strlen(needle);
	if (ioctl(fd, DRV_CMD_FIND_TASK, &r) < 0)
		die("FIND_TASK");
	if (r.result < 0) {
		fprintf(stderr, "[-] not found: %s\n", strerror((int)-r.result));
		return 1;
	}
	printf("%d\n", r.pid);
	return 0;
}

static int cmd_base(int pid, const char *mod)
{
	struct drv_base_req r;

	memset(&r, 0, sizeof(r));
	r.pid = pid;
	r.name = (u64)(uintptr_t)mod;
	if (ioctl(fd, DRV_CMD_MODULE_BASE, &r) < 0)
		die("MODULE_BASE");
	if (r.result < 0) {
		fprintf(stderr, "[-] base: %s\n", strerror((int)-r.result));
		return 1;
	}
	printf("base=0x%llx size=0x%llx\n",
	       (unsigned long long)r.base, (unsigned long long)r.vmsize);
	return 0;
}

static int cmd_read(int pid, unsigned long long addr, unsigned size)
{
	struct drv_mem_req r;
	unsigned char *buf = calloc(1, size);

	if (!buf)
		die("calloc");
	memset(&r, 0, sizeof(r));
	r.pid = pid;
	r.addr = addr;
	r.size = size;
	r.buf = (u64)(uintptr_t)buf;
	if (ioctl(fd, DRV_CMD_READ, &r) < 0)
		die("READ");
	if (r.result < 0) {
		fprintf(stderr, "[-] read: %s\n", strerror((int)-r.result));
		free(buf);
		return 1;
	}
	printf("read %lld bytes @ 0x%llx\n", (long long)r.result, addr);
	for (unsigned i = 0; i < (unsigned)r.result && i < 256; i++) {
		printf("%02x ", buf[i]);
		if ((i + 1) % 16 == 0)
			printf("\n");
	}
	printf("\n");
	free(buf);
	return 0;
}

static int cmd_write(int pid, unsigned long long addr, const char *hex)
{
	struct drv_mem_req r;
	unsigned char buf[256];
	size_t n = 0, len = strlen(hex);

	for (size_t i = 0; i + 1 < len && n < sizeof(buf); i += 2, n++) {
		unsigned v;
		if (sscanf(hex + i, "%2x", &v) != 1) {
			fprintf(stderr, "[-] bad hex at %zu\n", i);
			return 1;
		}
		buf[n] = (unsigned char)v;
	}
	memset(&r, 0, sizeof(r));
	r.pid = pid;
	r.addr = addr;
	r.size = (u32)n;
	r.buf = (u64)(uintptr_t)buf;
	if (ioctl(fd, DRV_CMD_WRITE, &r) < 0)
		die("WRITE");
	if (r.result < 0) {
		fprintf(stderr, "[-] write: %s\n", strerror((int)-r.result));
		return 1;
	}
	printf("wrote %lld bytes @ 0x%llx\n", (long long)r.result, addr);
	return 0;
}

static int cmd_vmas(int pid, int max)
{
	struct drv_vma_req r;
	struct drv_vma_entry *buf = calloc((size_t)max, sizeof(*buf));

	if (!buf)
		die("calloc");
	memset(&r, 0, sizeof(r));
	r.pid = pid;
	r.max = (u32)max;
	r.buf = (u64)(uintptr_t)buf;
	if (ioctl(fd, DRV_CMD_DUMP_VMAS, &r) < 0)
		die("DUMP_VMAS");
	if (r.result < 0) {
		fprintf(stderr, "[-] vmas: %s\n", strerror((int)-r.result));
		free(buf);
		return 1;
	}
	printf("%-4s %-18s %-18s %-6s %s\n", "idx", "start", "end", "prot", "name");
	for (u32 i = 0; i < r.count; i++) {
		char p[4] = { '-', '-', '-', 0 };
		if (buf[i].flags & DRV_VM_READ)  p[0] = 'r';
		if (buf[i].flags & DRV_VM_WRITE) p[1] = 'w';
		if (buf[i].flags & DRV_VM_EXEC)  p[2] = 'x';
		printf("%-4u 0x%016llx 0x%016llx %-6s %s\n", i,
		       (unsigned long long)buf[i].start,
		       (unsigned long long)buf[i].end, p, buf[i].name);
	}
	free(buf);
	return 0;
}


static int cmd_scan(int argc, char **argv)
{
	struct drv_scan_req r;
	struct drv_field fields[32];
	int nf = argc - 5;
	unsigned char *out;
	int i, e;

	if (nf <= 0 || nf > 32) {
		fprintf(stderr, "[-] need at least one off:size\n");
		return 1;
	}
	for (i = 0; i < nf; i++) {
		unsigned off, sz;

		if (sscanf(argv[5 + i], "%x:%u", &off, &sz) != 2) {
			fprintf(stderr, "[-] bad field spec: %s\n", argv[5 + i]);
			return 1;
		}
		fields[i].off = off;
		fields[i].size = sz;
		fields[i].tag = (u32)i;
		fields[i].pad = 0;
	}

	memset(&r, 0, sizeof(r));
	r.pid = atoi(argv[2]);
	r.array = strtoull(argv[3], NULL, 16);
	r.max = (u32)strtoul(argv[4], NULL, 0);
	r.field_count = (u32)nf;
	r.fields = (u64)(uintptr_t)fields;

	/* elem_size 未知，先按最大可能分配 */
	out = calloc(r.max, 8 + 32 * 64);
	if (!out)
		die("calloc");
	r.out = (u64)(uintptr_t)out;

	if (ioctl(fd, DRV_CMD_SCAN, &r) < 0)
		die("SCAN");
	if (r.result < 0) {
		fprintf(stderr, "[-] scan: %s\n", strerror((int)-r.result));
		free(out);
		return 1;
	}

	printf("count=%u elem_size=%u fields_ok=%lld\n", r.count, r.elem_size, (long long)r.result);
	for (e = 0; e < (int)r.count; e++) {
		unsigned char *base = out + (size_t)e * r.elem_size;
		u64 obj;

		memcpy(&obj, base, 8);
		printf("  [%02d] obj=0x%llx", e, (unsigned long long)obj);
		{
			unsigned acc = 8;

			for (i = 0; i < nf; i++) {
				printf(" f%d=", i);
				for (unsigned k = 0; k < fields[i].size; k++)
					printf("%02x", base[acc + k]);
				acc += fields[i].size;
			}
		}
		printf("\n");
	}
	free(out);
	return 0;
}

static void usage(const char *argv0)
{
	fprintf(stderr,
		"usage:\n"
		"  %s info\n"
		"  %s find <comm_substr>\n"
		"  %s base <pid> <module>\n"
		"  %s read <pid> <hexaddr> <size>\n"
		"  %s write <pid> <hexaddr> <hexbytes>\n"
		"  %s vmas <pid> [max]\n"
		"  %s scan <pid> <array_hex> <max> <off:size>...\n",
		argv0, argv0, argv0, argv0, argv0, argv0, argv0);
}

int main(int argc, char **argv)
{
	int ret = 0;

	setvbuf(stdout, NULL, _IONBF, 0);

	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}
	if (drv_open_checked() != 0)
		return 2;

	if (!strcmp(argv[1], "info") && argc == 2)
		ret = cmd_info();
	else if (!strcmp(argv[1], "find") && argc == 3)
		ret = cmd_find(argv[2]);
	else if (!strcmp(argv[1], "base") && argc == 4)
		ret = cmd_base(atoi(argv[2]), argv[3]);
	else if (!strcmp(argv[1], "read") && argc == 5)
		ret = cmd_read(atoi(argv[2]), strtoull(argv[3], NULL, 16), (unsigned)strtoul(argv[4], NULL, 0));
	else if (!strcmp(argv[1], "write") && argc == 5)
		ret = cmd_write(atoi(argv[2]), strtoull(argv[3], NULL, 16), argv[4]);
	else if (!strcmp(argv[1], "scan") && argc >= 6)
		ret = cmd_scan(argc, argv);
	else if (!strcmp(argv[1], "vmas") && (argc == 3 || argc == 4))
		ret = cmd_vmas(atoi(argv[2]), argc == 4 ? atoi(argv[3]) : 64);
	else {
		usage(argv[0]);
		ret = 1;
	}

	if (fd >= 0)
		close(fd);
	return ret;
}
