# Conformance tests: each src/<t>.c is built as a 32-bit PE, run under Wine (reference) and recompiled + run on the
# native host (src/native); stdout must match. `make -C tests/conformance -k -j`, or run.sh for the PASS/FAIL table.
SRC := ../../src/native
RT := ../../third_party/x86recomp
B := ../../build/conf
TESTS := $(basename $(notdir $(wildcard src/*.c)))
HOST_SRCS := memory loader imports probe runtime thread kernel32 config compat_imports ol_imports
FLAGS := -DRECOMP_FLAT_MEMORY -DRECOMP_GUEST_BASE=0x1000000000ull -fsigned-char -I$(RT)/runtime
CC32 := i686-w64-mingw32-gcc
CFLAGS32 ?= -O2 -fno-builtin -ffreestanding -nostdlib -nostartfiles -Wl,-e,_start -Wl,--strip-debug -Wall $(if $(VERBOSE),-DVERBOSE)
NM := i686-w64-mingw32-nm
CFLAGS32_sse := -msse2 -mfpmath=sse

all: $(TESTS:%=$(B)/%.result)

$(B)/h/%.o: $(SRC)/%.cpp $(SRC)/guest.h $(SRC)/win.h $(RT)/runtime/runtime.h
	@mkdir -p $(dir $@)
	g++ -std=c++17 -O1 -w $(FLAGS) -c -o $@ $<

$(B)/host.o: host.cpp $(SRC)/guest.h $(SRC)/win.h
	@mkdir -p $(B)
	g++ -std=c++17 -O1 -w $(FLAGS) -I$(SRC) -c -o $@ $<

$(B)/%.exe: src/%.c src/t.h
	@mkdir -p $(B)
	$(CC32) $(CFLAGS32) $(CFLAGS32_$*) -o $@ $< -lkernel32 -lgcc

# recompile every symbol of the exe, build with the host
$(B)/%.native: $(B)/%.exe $(B)/host.o $(HOST_SRCS:%=$(B)/h/%.o) config.py mkcsv.py $(RT)/tools/recomp.py $(RT)/runtime/runtime.h $(RT)/runtime/runtime_fp.h $(RT)/runtime/runtime_simd.h
	@rm -rf $(B)/$*_gen && mkdir -p $(B)/$*_gen
	$(NM) -S --defined-only $< | python3 -I mkcsv.py > $(B)/$*.csv
	CONF_EXE=$< CONF_CSV=$(B)/$*.csv \
	CONF_SETJMP=$$($(NM) $< | awk '$$3=="_my_setjmp"{print $$1}') CONF_LONGJMP=$$($(NM) $< | awk '$$3=="_my_longjmp"{print $$1}') \
	RECOMP_ROOT=$(CURDIR)/../.. python3 -I $(RT)/tools/recomp.py --config config.py --functions all --split 400 --out $(B)/$*_gen > $(B)/$*.recomp.log
	for f in $(B)/$*_gen/*.c; do gcc -std=c11 -O1 -w -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks $(FLAGS) -c -o $${f%.c}.o $$f & done; wait
	g++ -o $@ $(B)/host.o $(HOST_SRCS:%=$(B)/h/%.o) $(B)/$*_gen/*.o -pthread

$(B)/%.wine.out: $(B)/%.exe
	WINEDEBUG=-all timeout 60 wine $< > $@ 2> $(B)/$*.wine.err || echo "exit $$?" >> $@

$(B)/%.native.out: $(B)/%.native
	timeout 60 $< $(B)/$*.exe > $@ 2> $(B)/$*.native.err || echo "exit $$?" >> $@

$(B)/%.result: $(B)/%.wine.out $(B)/%.native.out
	@cmp -s $(B)/$*.wine.out $(B)/$*.native.out && tail -n1 $(B)/$*.wine.out | grep -qx END && echo PASS > $@ || { echo FAIL > $@; false; }

.SECONDARY:
