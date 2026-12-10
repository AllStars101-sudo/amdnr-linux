CC       ?= gcc
WIN_CC   ?= /opt/rocm/lib/llvm/bin/clang
WIN_LINK ?= /opt/rocm/lib/llvm/bin/lld-link

BUILD_DIR := build

CFLAGS_BRIDGE := -O2 -Wall -Wextra -fPIC -shared
CFLAGS_WIN    := --target=x86_64-pc-windows-msvc -O2 -Wall -Wextra \
                 -fno-builtin -fno-stack-protector -mno-stack-arg-probe \
                 -ffreestanding

.PHONY: all bridge trampoline test-exe clean

all: bridge trampoline

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

bridge: $(BUILD_DIR)/libamdnr_hip_bridge.so

$(BUILD_DIR)/libamdnr_hip_bridge.so: bridge/hip_bridge.c common/hip_bridge_abi.h | $(BUILD_DIR)
	$(CC) $(CFLAGS_BRIDGE) -o $@ bridge/hip_bridge.c -ldl

$(BUILD_DIR)/kernel32.lib: trampoline/kernel32.def | $(BUILD_DIR)
	$(WIN_LINK) /lib /machine:x64 /def:trampoline/kernel32.def /out:$@

$(BUILD_DIR)/amdhip64.obj: trampoline/amdhip64.c common/hip_bridge_abi.h | $(BUILD_DIR)
	$(WIN_CC) $(CFLAGS_WIN) -c -o $@ trampoline/amdhip64.c

$(BUILD_DIR)/amdhip64_7.dll: $(BUILD_DIR)/amdhip64.obj $(BUILD_DIR)/kernel32.lib trampoline/amdhip64.def
	$(WIN_LINK) /dll /machine:x64 /nodefaultlib /entry:_DllMainCRTStartup \
		/def:trampoline/amdhip64.def /out:$@ $(BUILD_DIR)/amdhip64.obj $(BUILD_DIR)/kernel32.lib

$(BUILD_DIR)/amdhip64_6.dll: $(BUILD_DIR)/amdhip64_7.dll
	cp $< $@

trampoline: $(BUILD_DIR)/amdhip64_7.dll $(BUILD_DIR)/amdhip64_6.dll

clean:
	rm -rf $(BUILD_DIR)
