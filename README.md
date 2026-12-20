# minikvm

[![build](https://github.com/Rivanfirdausa123/minikvm/actions/workflows/build.yml/badge.svg)](https://github.com/Rivanfirdausa123/minikvm/actions/workflows/build.yml)

A virtual machine monitor in about 250 lines of C, talking to `/dev/kvm`
directly. No QEMU, no libraries, just the ioctls.

It creates a VM with 1 MiB of RAM and one vCPU, loads a flat binary, runs it
in 16-bit real mode and handles the guest's port I/O. The sample guest is
113 bytes of machine code that prints a greeting and echoes whatever you
type back in upper case.

```
$ make run
./minikvm guest/hello.bin
Hello from the guest! Type something, Ctrl-D to stop.
hello, kvm
HELLO, KVM
Bye.
guest halted at 0x1029 after 83 exits
```

## Requirements

- Linux on x86_64 with KVM enabled (`ls /dev/kvm`)
- read and write access to `/dev/kvm`, usually by being in the `kvm` group
- gcc and binutils (`sudo apt install build-essential`)

## Build and run

```sh
make                         # builds minikvm and guest/hello.bin
./minikvm guest/hello.bin
./minikvm -v guest/hello.bin # also log every VM exit to stderr
```

To see only the exits, drop the guest's output:

```
$ printf 'ab' | ./minikvm -v guest/hello.bin >/dev/null
loaded 113 bytes at 0x1000
exit 1: out port 0xe9, 1 x 1 bytes, first 0x48
...
exit 55: in  port 0xe9, 1 x 1 bytes, first 0x61
exit 56: out port 0xe9, 1 x 1 bytes, first 0x41
...
guest halted at 0x1029 after 65 exits
```

## How it works

The whole life of the VM is a handful of ioctls, all in `minikvm.c`:

1. `open("/dev/kvm")` and `KVM_GET_API_VERSION` to check that the kernel
   speaks the stable API (version 12).
2. `KVM_CREATE_VM` returns a file descriptor for the new VM.
3. Guest RAM is plain anonymous memory from `mmap`. `KVM_SET_USER_MEMORY_REGION`
   tells KVM that this buffer is guest physical memory starting at 0.
4. `KVM_CREATE_VCPU` returns a file descriptor for the vCPU, and mapping it
   gives `struct kvm_run`, a page shared with the kernel that describes why
   the vCPU stopped.
5. `KVM_SET_SREGS` and `KVM_SET_REGS` set up the CPU. A fresh vCPU starts at
   `0xf000:0xfff0`, where a PC keeps its BIOS. There is no BIOS here, so
   every segment base goes to 0 and `rip` points at the guest code.
6. `KVM_RUN` runs the guest on the real CPU until it does something KVM
   wants userspace to deal with. That is a VM exit. `kvm_run->exit_reason`
   says what happened, minikvm handles it and calls `KVM_RUN` again.

The exits minikvm handles:

| Exit                      | Meaning                     | What minikvm does         |
|---------------------------|-----------------------------|---------------------------|
| `KVM_EXIT_IO`             | guest ran `IN` or `OUT`     | emulates the console      |
| `KVM_EXIT_HLT`            | guest ran `HLT`             | stops the VM              |
| `KVM_EXIT_SHUTDOWN`       | triple fault                | reports it and exits      |
| `KVM_EXIT_FAIL_ENTRY`     | the CPU refused the state   | reports the reason        |
| `KVM_EXIT_INTERNAL_ERROR` | KVM could not continue      | reports the suberror      |

Port I/O is where a VMM becomes a machine. For `KVM_EXIT_IO` the kernel puts
the port, direction and size in `kvm_run->io`, and the data itself inside
the same shared page at `io.data_offset`. On `OUT` minikvm reads it from
there, on `IN` it writes the answer there before the next `KVM_RUN`.

The only device is a console on port `0xe9`, the port Bochs and QEMU use for
debug output:

- `OUT` to `0xe9` writes a byte to stdout
- `IN` from `0xe9` reads a byte from stdin, or 0 once the input ends

Any other port reads as `0xff`, like an empty slot on real hardware, and
minikvm prints a warning.

Every single byte crosses into userspace and back, which is why the short
session above takes 83 exits. Real VMMs avoid most of these round trips
with paravirtual devices such as virtio, where the guest hands over whole
buffers at once.

## Writing a guest

A guest is a flat binary that minikvm loads at `0x1000` and starts in real
mode with all segments at 0. `guest/hello.s` is a good starting point:

```sh
cp guest/hello.s guest/mine.s
# edit guest/mine.s
make guest/mine.bin
./minikvm guest/mine.bin
```

The Makefile assembles `guest/*.s` with `as --32` and links it with
`-Ttext=0x1000 --oformat=binary`, so labels resolve to the right addresses.
The guest has the whole first megabyte of memory to itself. It should end
with `HLT`, otherwise it runs into whatever bytes follow.

To read what the assembler produced:

```sh
objdump -D -b binary -m i8086 --adjust-vma=0x1000 guest/hello.bin
```

## Where to go from here

minikvm stops where the interesting parts of a real VMM begin. Natural next
steps, roughly in order of effort:

- **Protected or long mode.** Set up a GDT and, for long mode, page tables
  in guest memory, then set `cr0`, `cr4` and `efer` through `KVM_SET_SREGS`.
  After that the guest can be compiled C.
- **MMIO.** Leave a hole in guest physical memory and handle
  `KVM_EXIT_MMIO` when the guest touches it.
- **Interrupts.** `KVM_CREATE_IRQCHIP` and `KVM_IRQ_LINE` to deliver a timer
  or a console interrupt instead of polling.
- **More vCPUs.** One thread per vCPU, each in its own `KVM_RUN` loop.
- **Booting Linux.** Load a bzImage following the x86 boot protocol and
  provide a serial port. This is roughly what Firecracker does, written in
  Rust on top of the [rust-vmm](https://github.com/rust-vmm) crates.

The kernel's own documentation of the API, `Documentation/virt/kvm/api.rst`,
is the reference for every ioctl used here.

## License

MIT, see [LICENSE](LICENSE).
