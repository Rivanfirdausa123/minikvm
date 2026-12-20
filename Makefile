CC     ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -Wall -Wextra

all: minikvm guest/hello.bin

minikvm: minikvm.c
	$(CC) $(CFLAGS) -o $@ $<

# Guests are flat binaries linked to run at 0x1000, where minikvm loads them.
guest/%.o: guest/%.s
	$(AS) --32 -o $@ $<

guest/%.bin: guest/%.o
	$(LD) -m elf_i386 -Ttext=0x1000 --oformat=binary -o $@ $<

run: all
	./minikvm guest/hello.bin

clean:
	rm -f minikvm guest/*.o guest/*.bin

.PHONY: all run clean
.SECONDARY:
