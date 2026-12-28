# Host tests of the pure parts of BoingTooth. Plain gcc, no packages beyond
# build-essential; run with `make -C tests/host`. Objects and binaries go to
# build-hosttests/, which .gitignore already covers (build-*/).
ROOT  := ../..
B     := $(ROOT)/build-hosttests
BT    := $(ROOT)/third_party/btstack
CC    ?= gcc

SAN   := -fsanitize=address,undefined -fno-sanitize-recover=undefined
CFLAGS := -std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
          -Wno-missing-field-initializers -Wno-overflow $(SAN) \
          -Istubs -I$(ROOT)/include -I$(ROOT)/src -I$(ROOT)/src/common -I$(ROOT)/src/core \
          -I$(ROOT)/src/device -I$(ROOT)/src/port -I$(ROOT)/obex -I$(ROOT)/tools \
          -I$(BT)/src -I$(BT)/src/classic -I$(BT)/src/ble -I$(BT)/platform/embedded

TESTS := cfg store signal sniff hid hidconn hidhost kbd h4 volume pacing names wbmenu dsp libc ring dt2712
BINS  := $(addprefix $(B)/test_,$(TESTS))

.PHONY: all clean FORCE
all: $(BINS)
	@rc=0; for t in $(BINS); do $$t || rc=1; done; exit $$rc

# The tests #include the source files under test: always rebuilt, no dependency lists
$(BINS) $(B)/libc_min32.o: FORCE

$(B)/test_cfg: test_cfg.c amiga_host.c | $(B)
	$(CC) $(CFLAGS) -o $@ $(filter-out FORCE,$^)

$(B)/test_store: test_store.c amiga_host.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -o $@ $(filter-out FORCE,$^)

$(B)/test_hid: test_hid.c amiga_host.c $(ROOT)/src/hid/hid_desc.c $(BT)/src/btstack_hid_parser.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -I$(ROOT)/src/hid -o $@ $(filter-out FORCE,$^)

# hid_main, hid_classic, hid_quirks, hid_out, hid_cache with a recorder in place
# of BTstack's hid_host
$(B)/test_hidconn: test_hidconn.c amiga_host.c $(ROOT)/src/hid/hid_desc.c $(ROOT)/src/hid/hid_report.c \
                   $(BT)/src/btstack_hid_parser.c $(BT)/src/btstack_util.c $(BT)/src/btstack_tlv.c | $(B)
	$(CC) $(CFLAGS) -I$(ROOT)/src/hid -o $@ $(filter-out FORCE,$^)

# BTstack's own hid_host.c, with our patch applied as the device build does
HH_PATCH := $(ROOT)/patches/btstack/0002-hid-host-disconnect-during-sdp-query.patch
$(B)/hid_host_patched.c: $(BT)/src/classic/hid_host.c $(HH_PATCH) FORCE | $(B)
	tr -d '\r' < $< > $@
	patch -s $@ $(HH_PATCH)

$(B)/test_hidhost: test_hidhost.c $(B)/hid_host_patched.c amiga_host.c $(BT)/src/btstack_util.c \
                   $(BT)/src/btstack_linked_list.c $(BT)/src/classic/sdp_util.c | $(B)
	$(CC) $(CFLAGS) -o $@ $(filter-out FORCE,$^)

# inp_keyboard.c without kbd_peek_qualifier(), its only 68k assembler
$(B)/inp_keyboard_host.c: $(ROOT)/src/input/inp_keyboard.c FORCE | $(B)
	sed -e '/^static UWORD kbd_peek_qualifier/,/^}/d' $< > $@

$(B)/test_kbd: test_kbd.c amiga_host.c $(B)/inp_keyboard_host.c $(ROOT)/src/input/inp_keytable.c $(ROOT)/src/hid/hid_desc.c \
               $(BT)/src/btstack_hid_parser.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -I$(ROOT)/src/hid -I$(B) -o $@ $(filter-out FORCE %_keyboard_host.c,$^)

# port_uart.c under BTstack's own H4 transport
$(B)/test_h4: test_h4.c amiga_host.c $(BT)/src/hci_transport_h4.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -o $@ $(filter-out FORCE,$^)

# aud_a2dp_set_volume() alone, out of aud_a2dp.c
$(B)/aud_set_volume_host.c: $(ROOT)/src/audio/aud_a2dp.c FORCE | $(B)
	sed -n '/^void aud_a2dp_set_volume/,/^}/p' $< > $@

$(B)/test_volume: test_volume.c $(B)/aud_set_volume_host.c amiga_host.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -I$(B) -o $@ $(filter-out FORCE %_volume_host.c,$^)

# link priority, writing and pacing, out of aud_a2dp.c
$(B)/aud_pacing_host.c: $(ROOT)/src/audio/aud_a2dp.c FORCE | $(B)
	sed -n '/^static const hci_cmd_t aud_bcm_acl_priority/,/^\/\* Timers /p' $< | sed '$$d' | sed '$$d' > $@

$(B)/test_pacing: test_pacing.c $(B)/aud_pacing_host.c amiga_host.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -I$(B) -o $@ $(filter-out FORCE %_pacing_host.c,$^)

# the menu and AppIcon part of obx_wb.c
$(B)/obx_wb_menu_host.c: $(ROOT)/obex/obx_wb.c FORCE | $(B)
	sed -n -e '/^#define ID_APPICON/,/^#define WB_TITLE_VERSION/p' -e '/^#define WB_RETRY_MS/,/^BOOL obx_wb_init/p' $< | sed '$$d' > $@

$(B)/test_wbmenu: test_wbmenu.c $(B)/obx_wb_menu_host.c amiga_host.c | $(B)
	$(CC) $(CFLAGS) -Wno-pointer-to-int-cast -I$(B) -o $@ $(filter-out FORCE %_menu_host.c,$^)

$(B)/test_signal: test_signal.c amiga_host.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -o $@ $(filter-out FORCE,$^)

# the sniff policy, out of core_conn.c
$(B)/core_sniff_host.c: $(ROOT)/src/core/core_conn.c FORCE | $(B)
	sed -n '/^\/\* ---- sniff ---/,/^\/\* ---- profile reports ---/p' $< > $@

$(B)/test_sniff: test_sniff.c $(B)/core_sniff_host.c amiga_host.c $(BT)/src/btstack_util.c | $(B)
	$(CC) $(CFLAGS) -I$(B) -o $@ $(filter-out FORCE %_sniff_host.c,$^)

# the property helpers and the BCM2712 probe, out of hw_dt.c
$(B)/hw_dt2712_host.c: $(ROOT)/src/hw/hw_dt.c FORCE | $(B)
	sed -n '/^\/\* ---- Property helpers/,/^\/\* ---- Address translation ---- \*\//p' $< > $@

$(B)/test_dt2712: test_dt2712.c $(B)/hw_dt2712_host.c amiga_host.c | $(B)
	$(CC) $(CFLAGS) -I$(B) -I$(ROOT)/src/hw -o $@ $(filter-out FORCE %_dt2712_host.c %/hw_dt2712_host.c,$^)

$(B)/test_names: test_names.c amiga_host.c | $(B)
	$(CC) $(CFLAGS) -o $@ $(filter-out FORCE,$^)

# ahi/ first: ahi/btstack_config.h wins over the device's one, as in the real build
$(B)/test_dsp: test_dsp.c amiga_host.c | $(B)
	$(CC) -I$(ROOT)/ahi $(CFLAGS) -I$(BT)/3rd-party/bluedroid/encoder/include \
	      -I$(BT)/3rd-party/bluedroid/decoder/include -o $@ $(filter-out FORCE,$^)

# libc_min.c is written for a 32-bit long (the 68k): its memory functions walk
# the data in "unsigned long" steps. The host's long is 64-bit, so a copy of the
# file with long -> int is generated into the build directory (a mechanical sed,
# long long stays) and its functions are renamed lm_*, so they do not replace
# the host's memcpy for the test program itself. Alignment checks are off for it:
# the unaligned long reads are intended on the 68040.
$(B)/libc_min32.c: $(ROOT)/src/common/libc_min.c | $(B)
	sed -e 's/unsigned long long/ULL_/g' -e 's/long long/LL_/g' -e 's/\blong\b/int/g' \
	    -e 's/ULL_/unsigned long long/g' -e 's/LL_/long long/g' \
	    -e 's/int labs(int v)/long labs(long v)/' $< > $@

$(B)/libc_min32.o: $(B)/libc_min32.c
	$(CC) $(CFLAGS) -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -D__NO_INLINE__ -fno-builtin -fno-sanitize=alignment -Wno-pointer-to-int-cast \
	      -Wno-int-to-pointer-cast -Wno-unused-function -c -o $@ $<
	nm -g --defined-only $@ | awk '$$2 == "T" { print $$3 " lm_" $$3 }' > $(B)/libc_min.syms
	objcopy --redefine-syms=$(B)/libc_min.syms $@

$(B)/test_libc: test_libc.c $(B)/libc_min32.o amiga_host.c | $(B)
	$(CC) $(CFLAGS) -fno-sanitize=alignment -o $@ $(filter-out FORCE,$^)

$(B)/test_ring: test_ring.c amiga_host.c | $(B)
	$(CC) $(CFLAGS) -I$(ROOT)/src/serial -o $@ $(filter-out FORCE,$^)

$(B):
	mkdir -p $@

FORCE:

clean:
	rm -rf $(B)
