// SPDX-License-Identifier: MIT
/*
 * minikvm - a tiny virtual machine monitor built directly on the KVM API.
 *
 * It creates a VM with 1 MiB of RAM and a single vCPU in 16-bit real mode,
 * loads a flat binary at 0x1000 and runs it until the guest executes HLT.
 *
 * The guest has one device, a console on I/O port 0xe9: OUT writes a byte to
 * stdout, IN reads a byte from stdin and returns 0 at end of input.
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define MEM_SIZE	0x100000	/* all that real mode can address */
#define LOAD_ADDR	0x1000
#define CONSOLE_PORT	0xe9

/* Three pages below 4 GiB that KVM may use for the real mode TSS on Intel. */
#define TSS_ADDR	0xfffbd000

struct vm {
	int kvm;
	int fd;
	int vcpu;
	uint8_t *mem;
	struct kvm_run *run;
};

static int verbose;
static unsigned long exits;

static void __attribute__((noreturn, format(printf, 1, 2)))
die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("minikvm: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

static int kvm_ioctl(int fd, unsigned long request, unsigned long arg,
		     const char *name)
{
	int ret = ioctl(fd, request, arg);

	if (ret < 0)
		die("%s: %s", name, strerror(errno));
	return ret;
}

#define KVM_IOCTL(fd, req, arg) kvm_ioctl(fd, req, (unsigned long)(arg), #req)

static void vm_create(struct vm *vm)
{
	struct kvm_userspace_memory_region region;
	int version, run_size;

	vm->kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
	if (vm->kvm < 0)
		die("/dev/kvm: %s", strerror(errno));

	version = KVM_IOCTL(vm->kvm, KVM_GET_API_VERSION, 0);
	if (version != KVM_API_VERSION)
		die("KVM API version %d, expected %d", version, KVM_API_VERSION);

	vm->fd = KVM_IOCTL(vm->kvm, KVM_CREATE_VM, 0);
	KVM_IOCTL(vm->fd, KVM_SET_TSS_ADDR, TSS_ADDR);

	/* Guest RAM is ordinary anonymous memory in this process. */
	vm->mem = mmap(NULL, MEM_SIZE, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (vm->mem == MAP_FAILED)
		die("mmap: %s", strerror(errno));

	region = (struct kvm_userspace_memory_region){
		.slot = 0,
		.guest_phys_addr = 0,
		.memory_size = MEM_SIZE,
		.userspace_addr = (uintptr_t)vm->mem,
	};
	KVM_IOCTL(vm->fd, KVM_SET_USER_MEMORY_REGION, &region);

	vm->vcpu = KVM_IOCTL(vm->fd, KVM_CREATE_VCPU, 0);

	/* struct kvm_run is shared with the kernel, it describes each exit. */
	run_size = KVM_IOCTL(vm->kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
	vm->run = mmap(NULL, run_size, PROT_READ | PROT_WRITE, MAP_SHARED,
		       vm->vcpu, 0);
	if (vm->run == MAP_FAILED)
		die("mmap kvm_run: %s", strerror(errno));
}

static void vm_load(struct vm *vm, const char *path)
{
	size_t len;
	FILE *f;

	f = fopen(path, "rb");
	if (!f)
		die("%s: %s", path, strerror(errno));

	len = fread(vm->mem + LOAD_ADDR, 1, MEM_SIZE - LOAD_ADDR, f);
	if (ferror(f))
		die("%s: read error", path);
	if (!feof(f))
		die("%s: does not fit in guest memory", path);
	if (len == 0)
		die("%s: file is empty", path);
	fclose(f);

	if (verbose)
		fprintf(stderr, "loaded %zu bytes at 0x%x\n", len, LOAD_ADDR);
}

/*
 * A vCPU comes out of reset at 0xf000:0xfff0, where a PC has its BIOS. There
 * is no BIOS here, so point every segment at 0 and start at the guest code.
 */
static void vcpu_init(struct vm *vm)
{
	struct kvm_sregs sregs;
	struct kvm_regs regs;

	KVM_IOCTL(vm->vcpu, KVM_GET_SREGS, &sregs);
	sregs.cs.base = sregs.cs.selector = 0;
	sregs.ds.base = sregs.ds.selector = 0;
	sregs.es.base = sregs.es.selector = 0;
	sregs.fs.base = sregs.fs.selector = 0;
	sregs.gs.base = sregs.gs.selector = 0;
	sregs.ss.base = sregs.ss.selector = 0;
	KVM_IOCTL(vm->vcpu, KVM_SET_SREGS, &sregs);

	memset(&regs, 0, sizeof(regs));
	regs.rip = LOAD_ADDR;
	regs.rflags = 0x2;	/* bit 1 is reserved and must be set */
	KVM_IOCTL(vm->vcpu, KVM_SET_REGS, &regs);
}

/*
 * The guest ran IN or OUT. The data sits inside struct kvm_run at
 * io.data_offset, as io.count items of io.size bytes each. The count is
 * usually 1, but KVM may batch string instructions such as REP OUTSB.
 */
static void handle_io(struct kvm_run *run)
{
	uint8_t *data = (uint8_t *)run + run->io.data_offset;
	int out = run->io.direction == KVM_EXIT_IO_OUT;
	uint32_t i;

	if (run->io.port != CONSOLE_PORT || run->io.size != 1) {
		fprintf(stderr, "minikvm: no device at port 0x%x\n", run->io.port);
		/* Reads from an empty port see all ones, as on real hardware. */
		if (!out)
			memset(data, 0xff, run->io.size * run->io.count);
		return;
	}

	for (i = 0; i < run->io.count; i++) {
		if (out) {
			putchar(data[i]);
		} else {
			int c = getchar();

			data[i] = c == EOF ? 0 : c;
		}
	}
	fflush(stdout);

	if (verbose)
		fprintf(stderr, "exit %lu: %-3s port 0x%x, %u x %u bytes, first 0x%02x\n",
			exits, out ? "out" : "in", run->io.port,
			run->io.count, run->io.size, data[0]);
}

static void vm_run(struct vm *vm)
{
	struct kvm_run *run = vm->run;
	struct kvm_regs regs;

	for (;;) {
		if (ioctl(vm->vcpu, KVM_RUN, 0) < 0) {
			if (errno == EINTR)
				continue;
			die("KVM_RUN: %s", strerror(errno));
		}
		exits++;

		switch (run->exit_reason) {
		case KVM_EXIT_IO:
			handle_io(run);
			break;
		case KVM_EXIT_HLT:
			KVM_IOCTL(vm->vcpu, KVM_GET_REGS, &regs);
			fprintf(stderr, "guest halted at 0x%llx after %lu exits\n",
				regs.rip - 1, exits);
			return;
		case KVM_EXIT_SHUTDOWN:
			die("guest shut down (triple fault)");
		case KVM_EXIT_FAIL_ENTRY:
			die("vCPU entry failed, hardware reason 0x%llx",
			    run->fail_entry.hardware_entry_failure_reason);
		case KVM_EXIT_INTERNAL_ERROR:
			die("KVM internal error, suberror %u", run->internal.suberror);
		default:
			die("unhandled exit reason %u", run->exit_reason);
		}
	}
}

int main(int argc, char **argv)
{
	struct vm vm;
	int opt;

	while ((opt = getopt(argc, argv, "vh")) != -1) {
		switch (opt) {
		case 'v':
			verbose = 1;
			break;
		default:
			fprintf(stderr, "usage: %s [-v] guest.bin\n", argv[0]);
			return opt == 'h' ? 0 : 1;
		}
	}
	if (optind != argc - 1) {
		fprintf(stderr, "usage: %s [-v] guest.bin\n", argv[0]);
		return 1;
	}

	vm_create(&vm);
	vm_load(&vm, argv[optind]);
	vcpu_init(&vm);
	vm_run(&vm);

	return 0;
}
