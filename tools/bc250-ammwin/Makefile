# ammwin: out-of-tree build against the running kernel, with the kernel's compiler (clang + lld).
#   make            module (ammwin.ko) and ammwin-test
#   make clean
KDIR ?= /usr/lib/modules/$(shell uname -r)/build

obj-m := ammwin.o

all: modules ammwin-test

modules:
	$(MAKE) -C $(KDIR) M=$(CURDIR) LLVM=1 modules

ammwin-test: ammwin-test.c ammwin.h
	cc -O2 -g -std=gnu11 -Wall -Wextra -pthread ammwin-test.c -o ammwin-test

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) LLVM=1 clean
	rm -f ammwin-test

.PHONY: all modules clean
