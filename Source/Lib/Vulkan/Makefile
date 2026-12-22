CPPFLAGS += -Ibuild -I../Codec -I../Codec/avm_compat -I../C_DEFAULT -I../Globals -I../../API
CFLAGS += -O2 -ffunction-sections -Wall
.PHONY: check
check: build/check
	./build/check

build/sad_spv.h: sad.comp
	mkdir -p build
	glslangValidator -V --vn sad_spv -o $@ $<

build/check: check.c compute.c compute.h build/sad_spv.h ../C_DEFAULT/compute_sad_c.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) $(LDFLAGS) -Wl,--gc-sections -lvulkan -o $@
