# Silex Linux Recovery - Build and Host Test Makefile

CC            ?= gcc
CROSS_COMPILE ?= aarch64-linux-gnu-
ARM64_CC      := $(CROSS_COMPILE)gcc
ARM64_STRIP   := $(CROSS_COMPILE)strip
DTC           ?= dtc
PYTHON        ?= python3
BUILD_DIR     ?= build

WARN_FLAGS    := -Wall -Wextra -Werror
ASAN_FLAGS    := -O1 -g $(WARN_FLAGS) -fsanitize=address,undefined
OPT_FLAGS     := -O2 $(WARN_FLAGS)

HOST_DIR      := $(BUILD_DIR)/host
ARM64_DIR     := $(BUILD_DIR)/arm64

UI_DEPS       := src/silex-ui.c $(wildcard src/silex-ui-*.h src/silex-power.h src/silex-task-*.h src/silex-fscrypt.h src/font_*.h)
ADBD_DEPS     := src/silex-adbd.c src/silex-adb-sync.h src/silex-power.h src/silex-fscrypt.h

.PHONY: all help arm64 dtb preview check-shell test-py test-c test clean

all: help

help:
	@printf '%s\n' \
		'Targets:' \
		'  make test         Run shell/LF checks, Python unit tests, and C sanitizer tests' \
		'  make test-py      Run Python host unit tests' \
		'  make test-c       Build and run all native C host tests' \
		'  make check-shell  Check shell syntax and LF line endings' \
		'  make arm64        Cross-compile static ARM64 silex-ui and silex-adbd' \
		'  make dtb          Compile kernel/dts/dandelion-recovery.dts' \
		'  make preview      Build host silex-ui preview renderer' \
		'  make clean        Remove BUILD_DIR ($(BUILD_DIR))'

$(HOST_DIR) $(ARM64_DIR):
	@mkdir -p $@

arm64: $(ARM64_DIR)/silex-ui $(ARM64_DIR)/silex-adbd

$(ARM64_DIR)/silex-ui: $(UI_DEPS) | $(ARM64_DIR)
	$(ARM64_CC) -static $(OPT_FLAGS) -o $@ src/silex-ui.c -lutil
	$(ARM64_STRIP) $@

$(ARM64_DIR)/silex-adbd: $(ADBD_DEPS) | $(ARM64_DIR)
	$(ARM64_CC) -static $(OPT_FLAGS) -o $@ src/silex-adbd.c -lutil -pthread
	$(ARM64_STRIP) $@

dtb: $(BUILD_DIR)/dandelion-recovery.dtb

$(BUILD_DIR)/dandelion-recovery.dtb: kernel/dts/dandelion-recovery.dts | $(BUILD_DIR)
	$(DTC) -I dts -O dtb -o $@ $<

$(BUILD_DIR):
	@mkdir -p $@

preview: $(HOST_DIR)/silex-ui-preview

$(HOST_DIR)/silex-ui-preview: $(UI_DEPS) | $(HOST_DIR)
	$(CC) $(OPT_FLAGS) -o $@ src/silex-ui.c -lutil

check-shell:
	bash -n scripts/build-recovery.sh
	bash -n scripts/check-initramfs.sh
	bash -n scripts/fetch-alpine-rootfs.sh
	bash -n scripts/install-android-ota-runtime.sh
	sh -n overlay/etc/init.d/rcS
	$(PYTHON) -c 'from pathlib import Path; import sys; files = list(Path("scripts").glob("*.sh")) + [Path("overlay/etc/init.d/rcS"), Path("overlay/etc/shadow"), Path("Makefile")] + list(Path("overlay/usr/local/lib/silex").glob("*.py")); bad = [p.as_posix() for p in files if b"\r\n" in p.read_bytes()]; sys.exit("CRLF detected: " + ", ".join(bad)) if bad else print(f"LF OK ({len(files)} files)")'

test-py:
	$(PYTHON) -m unittest discover -s tests -p 'test_*.py'

$(HOST_DIR)/test-ui: tests/test_ui.c $(UI_DEPS) | $(HOST_DIR)
	$(CC) $(ASAN_FLAGS) -o $@ tests/test_ui.c -lutil

$(HOST_DIR)/test-adbd: tests/test_adbd.c $(ADBD_DEPS) | $(HOST_DIR)
	$(CC) $(OPT_FLAGS) -o $@ tests/test_adbd.c -pthread -lutil

$(HOST_DIR)/test-power: tests/test_power.c src/silex-power.h | $(HOST_DIR)
	$(CC) $(OPT_FLAGS) -o $@ tests/test_power.c

$(HOST_DIR)/test-task-protocol: tests/test_task_protocol.c src/silex-task-protocol.h src/silex-task-json.h | $(HOST_DIR)
	$(CC) $(ASAN_FLAGS) -o $@ tests/test_task_protocol.c

$(HOST_DIR)/test-mount-info: tests/test_mount_info.c src/silex-ui-mount-info.h | $(HOST_DIR)
	$(CC) $(ASAN_FLAGS) -o $@ tests/test_mount_info.c

$(HOST_DIR)/test-sync-fscrypt: tests/test_sync_fscrypt.c $(ADBD_DEPS) | $(HOST_DIR)
	$(CC) $(ASAN_FLAGS) -o $@ tests/test_sync_fscrypt.c -pthread -lutil

test-c: $(HOST_DIR)/test-ui $(HOST_DIR)/test-adbd $(HOST_DIR)/test-power $(HOST_DIR)/test-task-protocol $(HOST_DIR)/test-mount-info $(HOST_DIR)/test-sync-fscrypt
	ASAN_OPTIONS=detect_leaks=0 $(HOST_DIR)/test-ui
	timeout 10 $(HOST_DIR)/test-adbd
	$(HOST_DIR)/test-power
	$(HOST_DIR)/test-task-protocol
	$(HOST_DIR)/test-mount-info
	$(HOST_DIR)/test-sync-fscrypt

test: check-shell test-py test-c

clean:
	rm -rf $(BUILD_DIR)
