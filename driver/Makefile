# pad driver, wii = wii mode, vc = virtual console
#   make [OUT=dir]   needs devkitARM
PREFIX ?= $(DEVKITARM)/bin/arm-none-eabi-
CC     := $(PREFIX)gcc
OUT    ?= ../build/driver

# where the ios has room for us
wii_FLAGS :=
# free in every ios from 28 up, and in d2x
wii_CODE  := 0x136b4000
wii_DATA  := 0x136c0000
# the last two only make it smaller
vc_FLAGS  := -DPRO2VWII_VC -flto -fno-inline-functions-called-once -fno-tree-forwprop
vc_CODE   := 0x138d9000
vc_DATA   := 0x138e2000

ARCH   := -mcpu=arm926ej-s -mthumb -mthumb-interwork -mbig-endian
CFLAGS := $(ARCH) -std=gnu11 -Os -g3 -DNDEBUG -ffreestanding -fomit-frame-pointer \
          -ffunction-sections -fno-builtin -Wall -Iinclude
KEEP   := pro2vwii_oh1_bootstrap OH1_IOS_ReceiveMessage_hook OH1_IOS_ResourceReply_hook
wii_KEEP := pro2vwii_reload
vc_KEEP := pro2vwii_vc_relaunch

SOURCES := main pad_usb files events hci_state injmessage small_div wupc_bridge bloopair_compat ble_host ble_pads \
           classic_pads pad_device vwii_virtual libc wiimote_crypto conf pro2_log
wii_SOURCES := $(SOURCES) syscalls reload reload_entry
vc_SOURCES  := $(SOURCES) vc drc_pad syscalls

all: $(OUT)/wii/driver.elf $(OUT)/vc/driver.elf

define variant
$(OUT)/$(1)/%.o: source/%.c Makefile
	@mkdir -p $$(@D)
	@echo "  $(1) $$(<F)"
	@$$(CC) $$(CFLAGS) $$($(1)_FLAGS) -MMD -c $$< -o $$@
$(OUT)/$(1)/%.o: source/%.s Makefile
	@mkdir -p $$(@D)
	@$$(CC) $$(ARCH) -c $$< -o $$@
$(OUT)/$(1)/driver.elf: $$($(1)_SOURCES:%=$(OUT)/$(1)/%.o) link.ld
	@$$(CC) $$(ARCH) -nostartfiles -nostdlib -static -Wl,-T,link.ld,-Map,$$(@:.elf=.map),--gc-sections \
	    -Wl,--defsym=DRIVER_CODE=$$($(1)_CODE),--defsym=DRIVER_DATA=$$($(1)_DATA) \
	    $$(KEEP:%=-Wl,--undefined=%) $$($(1)_KEEP:%=-Wl,--undefined=%) \
	    -o $$@ $$($(1)_SOURCES:%=$(OUT)/$(1)/%.o) -lgcc
-include $$(wildcard $(OUT)/$(1)/*.d)
endef
$(eval $(call variant,wii))
$(eval $(call variant,vc))
# gcc calls these on its own
$(OUT)/vc/libc.o $(OUT)/vc/small_div.o: vc_FLAGS += -fno-lto

.PHONY: all
