# Path to your kernel source tree for 5.4.214
# Change this if your tree is elsewhere.

obj-m += rbtree_pool_bench.o

# Test using "regcache_pool_demo.c"
# to use "bench_main.c" (benchmarking memory pooling independent of regcache-rbtree.c), replace "regcache_pool_demo.o" with "bench_main.o"
rbtree_pool_bench-objs := regcache_pool_demo.o calclock.o

KDIR    := /lib/modules/$(shell uname -r)/build
PWD     := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean



