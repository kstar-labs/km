# mem-lab v0：独立的 x86_64 实验底座（不依赖 kt/task-lab）
#
#   make                构建 build/kernel.bin
#   make run            在 QEMU（KVM/TCG 自动）下运行底座自测并显示串口
#   make test           正常路径自测（Multiboot mmap）
#   make test-fallback  强制 mem_upper 回退地图并自测
#   make test-negative  故意失败，验证失败路径和 harness
#   make test-exception 触发 #UD，验证异常现场和 panic
#   make test-pmm       阶段 2：memmap + bitmap PMM 自测
#   make test-buddy     阶段 3：order buddy 自测
#   make test-slab      阶段 4：slab/kmalloc 自测
#   make test-pgtable   阶段 6a/6b/6c：walk、map/unmap、范围、生命周期自测
#   make test-page-cache 可选 km_page_cache 层自测
#   make test-activation 阶段 6d：x86_64 真实页表激活/本地 TLB 自测
#   make test-vmalloc    阶段 6：vmalloc/VA 区间管理自测
#   make single-header  生成 build/single-header/km.h（STB 单头发布）
#   make check-single-header 独立编译/链接单头
#   make test-all       核心边界/单头检查 + 全部测试目标
#   make clean

SHELL            := /bin/bash
QEMU             ?= qemu-system-x86_64

# 优先 KVM；/dev/kvm 打不开时（沙箱/CI）回退到 TCG。可用
#   make test QEMU_ACCEL=tcg
# 显式覆盖。检测用打开设备而不是 test -r，因为 ACL/沙箱可能
# 让 stat 可见但 open 被拒绝。
QEMU_ACCEL       ?= $(shell python3 -c 'import os; fd = os.open("/dev/kvm", os.O_RDWR); os.close(fd)' 2>/dev/null && echo kvm || echo tcg)
QEMU_CPU         ?= $(if $(filter kvm,$(QEMU_ACCEL)),host,max)

CC               := gcc
AR               := ar
KTYPES_INCLUDE   ?= ../ktypes/include
BUILD_DIR        := build
OBJ_DIR          := $(BUILD_DIR)/obj
KERNEL_ELF       := $(BUILD_DIR)/kernel.elf
KERNEL_BIN       := $(BUILD_DIR)/kernel.bin
TEST_TIMEOUT     ?= 10

CFLAGS  := -std=gnu11 -O2 -g -Wall -Wextra -Werror
CFLAGS  += -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns
CFLAGS  += -fno-strict-aliasing
CFLAGS  += -fno-stack-protector -fno-stack-clash-protection -fno-common
CFLAGS  += -fno-pic -fno-pie -mcmodel=small -mno-red-zone
CFLAGS  += -mno-mmx -mno-sse -mno-sse2 -mno-80387
CFLAGS  += -fno-asynchronous-unwind-tables -fno-unwind-tables
CFLAGS  += -U_FORTIFY_SOURCE -nostdinc -Iinclude -I$(KTYPES_INCLUDE)
CFLAGS  += -MMD -MP
export KTYPES_INCLUDE

LDFLAGS := -nostdlib -nostartfiles -nodefaultlibs -no-pie
LDFLAGS += -Wl,-T,arch/x86_64/link.ld
LDFLAGS += -Wl,-z,max-page-size=0x1000 -Wl,--build-id=none

C_SRCS := \
	arch/x86_64/trap.c \
	host/main.c \
	host/boot.c \
	host/console.c \
	host/serial.c \
	host/panic.c \
	host/platform.c \
	host/km_host.c \
	arch/x86_64/mmu.c \
	lib/string.c \
	kernel/version.c \
	kernel/memmap.c \
	kernel/pmm.c \
	kernel/buddy.c \
	kernel/page_provider.c \
	kernel/page_cache.c \
	kernel/mmu.c \
	kernel/slab.c \
	kernel/vmalloc.c \
	kernel/pgtable.c \
	backends/x86_64/pgtable.c \
	backends/aarch64/pgtable.c \
	backends/riscv64/pgtable.c \
	tests/test_runner.c \
	tests/base_tests.c \
	tests/pmm_tests.c \
	tests/buddy_tests.c \
	tests/slab_tests.c \
	tests/pgtable_tests.c \
	tests/page_cache_tests.c \
	tests/activation_tests.c \
	tests/vmalloc_tests.c

ASM_SRCS := arch/x86_64/boot.S arch/x86_64/exception.S arch/x86_64/fault_probe.S

C_OBJS   := $(patsubst %.c,$(OBJ_DIR)/%.c.o,$(C_SRCS))
ASM_OBJS := $(patsubst %.S,$(OBJ_DIR)/%.S.o,$(ASM_SRCS))
OBJS     := $(C_OBJS) $(ASM_OBJS)
DEPS     := $(OBJS:.o=.d)

QEMU_BASE := -machine q35 -accel $(QEMU_ACCEL) -cpu $(QEMU_CPU) -smp 1 -m 256M \
             -display none -monitor none -no-reboot \
             -device isa-debug-exit,iobase=0xf4,iosize=0x04

.PHONY: all kernel run test test-fallback test-negative test-exception test-pmm test-buddy test-slab test-pgtable test-page-cache test-activation test-vmalloc test-all single-header check-single-header check-core-independence clean

all: kernel

kernel: $(KERNEL_BIN)

$(KERNEL_BIN): $(KERNEL_ELF)
	objcopy -O binary $< $@

$(KERNEL_ELF): $(OBJS) arch/x86_64/link.ld Makefile
	$(CC) $(LDFLAGS) -o $@ $(OBJS)

$(OBJ_DIR)/%.c.o: %.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.S.o: %.S Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

run: $(KERNEL_BIN)
	@$(QEMU) $(QEMU_BASE) -serial stdio -append "selftest=base" -kernel $(KERNEL_BIN) | tee $(BUILD_DIR)/run.log; \
	rc=$${PIPESTATUS[0]}; \
	if grep -q "mem-lab: PASS" $(BUILD_DIR)/run.log; then exit 0; fi; \
	echo "run: no PASS marker (qemu exit $$rc)"; exit $$rc

test: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=base" \
		--log $(BUILD_DIR)/test-base.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] base.km-version" \
		--expect "[PASS] base.multiboot" \
		--expect "[PASS] base.memory-map" \
		--expect "[PASS] base.kernel-image" \
		--expect "[PASS] base.metadata-arena" \
		--expect "[PASS] base.host-port" \
		--expect "[PASS] base.reserved-ranges" \
		--expect "[PASS] base.breakpoint-trap" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

test-fallback: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=base memmap=fallback" \
		--log $(BUILD_DIR)/test-fallback.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=fallback" \
		--expect "[PASS] base.memory-map" \
		--expect "[PASS] base.reserved-ranges" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

test-negative: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=base-fail" \
		--log $(BUILD_DIR)/test-negative.log \
		--expect "[PASS] base.multiboot" \
		--expect "[FAIL] base.deliberate-failure" \
		--expect "mem-lab: FAIL" \
		--expect-exit 3 \
		--forbid "mem-lab: PASS"

test-exception: $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=fatal-ud" \
		--log $(BUILD_DIR)/test-exception.log \
		--expect "EXCEPTION: #UD invalid opcode" \
		--expect "PANIC: fatal CPU exception" \
		--expect-exit 3 \
		--forbid "mem-lab: PASS"

check-core-independence:
	@if grep -R -n -E '#include[[:space:]]+"(arch/|host/|kt/|km/backends/|boot\.h|console\.h|multiboot\.h|panic\.h|platform\.h|serial\.h|string\.h|trap\.h|arg\.h|test\.h)' kernel include/km; then \
		echo "check-core-independence: forbidden architecture/base include"; exit 1; \
	else echo "check-core-independence: OK"; fi

# 阶段 2：内存地图 + bitmap PMM 自测。
test-pmm: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=pmm" \
		--log $(BUILD_DIR)/test-pmm.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] pmm.memmap-normalize" \
		--expect "[PASS] pmm.metadata-size" \
		--expect "[PASS] pmm.init-errors" \
		--expect "[PASS] pmm.basic-alloc-free" \
		--expect "[PASS] pmm.raw-map" \
		--expect "[PASS] pmm.reserved-exclusion" \
		--expect "[PASS] pmm.free-errors" \
		--expect "[PASS] pmm.reserve-overlap" \
		--expect "[PASS] pmm.reserve-busy" \
		--expect "[PASS] pmm.reserve-errors" \
		--expect "[PASS] pmm.initial-reserved-overlap" \
		--expect "[PASS] pmm.zero-address" \
		--expect "[PASS] pmm.multiple-instances" \
		--expect "[PASS] pmm.stress" \
		--expect "[PASS] pmm.boot-map" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

# 阶段 3：buddy 物理页分配器自测。
test-buddy: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=buddy" \
		--log $(BUILD_DIR)/test-buddy.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] buddy.metadata-size" \
		--expect "[PASS] buddy.init-errors" \
		--expect "[PASS] buddy.alloc-split-coalesce" \
		--expect "[PASS] buddy.range-boundaries" \
		--expect "[PASS] buddy.initial-reserved" \
		--expect "[PASS] buddy.fragmentation" \
		--expect "[PASS] buddy.reserve" \
		--expect "[PASS] buddy.reserve-busy" \
		--expect "[PASS] buddy.free-errors" \
		--expect "[PASS] buddy.zero-address" \
		--expect "[PASS] buddy.multiple-instances" \
		--expect "[PASS] buddy.stress" \
		--expect "[PASS] buddy.boot-map" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

# 阶段 4：slab/kmalloc 自测。
test-slab: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=slab" \
		--log $(BUILD_DIR)/test-slab.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] slab.metadata-size" \
		--expect "[PASS] slab.init-errors" \
		--expect "[PASS] slab.classes" \
		--expect "[PASS] slab.empty-return" \
		--expect "[PASS] slab.reuse" \
		--expect "[PASS] slab.slab-capacity" \
		--expect "[PASS] slab.free-errors" \
		--expect "[PASS] slab.large" \
		--expect "[PASS] slab.large-capacity" \
		--expect "[PASS] slab.provider-pmm" \
		--expect "[PASS] slab.oom" \
		--expect "[PASS] slab.stress" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

# 阶段 6a：页表几何/三种架构 page walk 自测。
test-pgtable: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=pgtable" \
		--log $(BUILD_DIR)/test-pgtable.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] pgtable.formats" \
		--expect "[PASS] pgtable.x86_64" \
		--expect "[PASS] pgtable.aarch64" \
		--expect "[PASS] pgtable.riscv64-sv39" \
		--expect "[PASS] pgtable.riscv64-sv39x4" \
		--expect "[PASS] pgtable.x86-ept" \
		--expect "[PASS] pgtable.aarch64-stage2" \
		--expect "[PASS] pgtable.invalid" \
		--expect "[PASS] pgtable.map-unmap" \
		--expect "[PASS] pgtable.map-rollback" \
		--expect "[PASS] pgtable.huge-split" \
		--expect "[PASS] pgtable.root-lifecycle" \
		--expect "[PASS] pgtable.map-range" \
		--expect "[PASS] pgtable.unmap-range" \
		--expect "[PASS] pgtable.high-range" \
		--expect "[PASS] pgtable.update-page" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

# 可选 km_page_cache 层自测。
test-page-cache: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=page-cache" \
		--log $(BUILD_DIR)/test-page-cache.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] page_cache.init-errors" \
		--expect "[PASS] page_cache.empty-full" \
		--expect "[PASS] page_cache.refill-drain" \
		--expect "[PASS] page_cache.uninitialized" \
		--expect "[PASS] page_cache.pmm-provider" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

# 阶段 6d-1：x86_64 单核真实激活烟测。
test-activation: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=activation" \
		--log $(BUILD_DIR)/test-activation.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] activation.mmu-api" \
		--expect "[PASS] activation.x86_64-cr3" \
		--expect "[PASS] activation.x86_64-tlb" \
		--expect "[PASS] activation.x86_64-vmalloc" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

# 阶段 6：vmalloc/VA 区间管理自测。
test-vmalloc: check-core-independence $(KERNEL_BIN)
	python3 tests/qemu_harness.py \
		--qemu "$(QEMU)" --kernel "$(KERNEL_BIN)" \
		--accel "$(QEMU_ACCEL)" --cpu "$(QEMU_CPU)" \
		--timeout $(TEST_TIMEOUT) \
		--append "selftest=vmalloc" \
		--log $(BUILD_DIR)/test-vmalloc.log \
		--expect "[mem-lab] x86_64 BSP reached C" \
		--expect "boot: map source=multiboot-mmap" \
		--expect "[PASS] vmalloc.init-errors" \
		--expect "[PASS] vmalloc.alloc-guard" \
		--expect "[PASS] vmalloc.rollback" \
		--expect "[PASS] vmalloc.reuse" \
		--expect "[PASS] vmalloc.stress" \
		--expect "mem-lab: PASS" \
		--forbid "[FAIL]" \
		--forbid "PANIC:"

single-header:
	python3 tools/amalgamate.py

check-single-header: single-header
	CC="$(CC)" python3 tests/check_single_header.py

test-all: check-core-independence check-single-header
	@$(MAKE) --no-print-directory test
	@$(MAKE) --no-print-directory test-fallback
	@$(MAKE) --no-print-directory test-negative
	@$(MAKE) --no-print-directory test-exception
	@$(MAKE) --no-print-directory test-pmm
	@$(MAKE) --no-print-directory test-buddy
	@$(MAKE) --no-print-directory test-slab
	@$(MAKE) --no-print-directory test-pgtable
	@$(MAKE) --no-print-directory test-page-cache
	@$(MAKE) --no-print-directory test-activation
	@$(MAKE) --no-print-directory test-vmalloc

-include $(DEPS)

clean:
	rm -rf $(BUILD_DIR)
