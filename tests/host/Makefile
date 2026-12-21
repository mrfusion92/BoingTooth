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

TESTS := cfg store hid names dsp libc ring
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
