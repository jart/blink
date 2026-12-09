#-*-mode:makefile-gmake;indent-tabs-mode:t;tab-width:8;coding:utf-8-*-┐
#── vi: set et ft=make ts=8 tw=8 fenc=utf-8 :vi ──────────────────────┘

# extracts .tar.xz archive $(1) into directory $(2). openbsd's tar has
# no -J flag, so we pipe through xz when it's installed. otherwise tar
# -J is used, since some systems lack xz, e.g. macos, whose tar has it
untarxz = if command -v xz >/dev/null 2>&1; then xz -dc $(1) | tar -C $(2) -xf -; else tar -C $(2) -xJf $(1); fi

third_party/gcc/%.xz: third_party/gcc/%.xz.sha256 o/tool/sha256sum
	curl -so $@ https://justine.storage.googleapis.com/compilers/$(subst third_party/gcc/,,$@)
	o/tool/sha256sum -c $<

o/$(MODE)/i486/%.o: %.c o/third_party/gcc/i486/bin/i486-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/i486/bin/i486-linux-musl-gcc -static $(filter-out -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/i486/%.o: %.s o/third_party/gcc/i486/bin/i486-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/i486/bin/i486-linux-musl-as -o $@ $<

o/$(MODE)/i486/%.o: %.S o/third_party/gcc/i486/bin/i486-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/i486/bin/i486-linux-musl-gcc $(CPPFLAGS_STATIC) $(CPPFLAGS) -c -o $@ $<

o/$(MODE)/x86_64/%.o: %.c o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc -static $(filter-out -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/x86_64/%.o: %.s o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64/bin/x86_64-linux-musl-as -o $@ $<

o/$(MODE)/x86_64/%.o: %.S o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc $(CPPFLAGS_STATIC) $(CPPFLAGS) -c -o $@ $<

o/$(MODE)/x86_64-gcc48/%.o: %.c o/third_party/gcc/x86_64-gcc48/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64-gcc48/bin/x86_64-linux-musl-gcc -static $(filter-out -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/x86_64-gcc48/%.o: %.S o/third_party/gcc/x86_64-gcc48/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64-gcc48/bin/x86_64-linux-musl-gcc $(CPPFLAGS_STATIC) $(CPPFLAGS) -c -o $@ $<

o/$(MODE)/x86_64-gcc49/%.o: %.c o/third_party/gcc/x86_64-gcc49/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64-gcc49/bin/x86_64-linux-musl-gcc -static $(filter-out -fcf-protection=%,$(CFLAGS)) -Wno-unused-value $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/x86_64-gcc49/%.o: %.S o/third_party/gcc/x86_64-gcc49/bin/x86_64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/x86_64-gcc49/bin/x86_64-linux-musl-gcc $(CPPFLAGS_STATIC) $(CPPFLAGS) -c -o $@ $<

o/$(MODE)/m68k/%.o: %.c o/third_party/gcc/m68k/bin/m68k-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/m68k/bin/m68k-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/arm/%.o: %.c o/third_party/gcc/arm/bin/arm-linux-musleabi-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/arm/bin/arm-linux-musleabi-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/aarch64/%.o: %.c o/third_party/gcc/aarch64/bin/aarch64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/aarch64/bin/aarch64-linux-musl-gcc -static $(filter-out -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/riscv64/%.o: %.c o/third_party/gcc/riscv64/bin/riscv64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/riscv64/bin/riscv64-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/mips/%.o: %.c o/third_party/gcc/mips/bin/mips-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/mips/bin/mips-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/mipsel/%.o: %.c o/third_party/gcc/mipsel/bin/mipsel-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/mipsel/bin/mipsel-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/mips64/%.o: %.c o/third_party/gcc/mips64/bin/mips64-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/mips64/bin/mips64-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/mips64el/%.o: %.c o/third_party/gcc/mips64el/bin/mips64el-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/mips64el/bin/mips64el-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/s390x/%.o: %.c o/third_party/gcc/s390x/bin/s390x-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/s390x/bin/s390x-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/microblaze/%.o: %.c o/third_party/gcc/microblaze/bin/microblaze-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/microblaze/bin/microblaze-linux-musl-gcc -static $(filter-out -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/powerpc/%.o: %.c o/third_party/gcc/powerpc/bin/powerpc-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/powerpc/bin/powerpc-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/$(MODE)/powerpc64le/%.o: %.c o/third_party/gcc/powerpc64le/bin/powerpc64le-linux-musl-gcc o/musl/config.h $(VM)
	@mkdir -p $(@D)
	$(VM) o/third_party/gcc/powerpc64le/bin/powerpc64le-linux-musl-gcc -static $(filter-out -mtune=generic -fcf-protection=%,$(CFLAGS)) $(CPPFLAGS_STATIC) $(CPPFLAGS) $(TARGET_ARCH) -c -o $@ $<

o/third_party/gcc/i486/bin/i486-linux-musl-gcc:			\
		third_party/gcc/x86_64-linux-musl__i486-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/i486
	$(call untarxz,$<,o/third_party/gcc/i486)
	touch $@

o/third_party/gcc/m68k/bin/m68k-linux-musl-gcc:			\
		third_party/gcc/x86_64-linux-musl__m68k-linux-musl__gcc-5.3.0.tar.xz
	mkdir -p o/third_party/gcc/m68k
	$(call untarxz,$<,o/third_party/gcc/m68k)
	touch $@

o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__x86_64-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/x86_64
	$(call untarxz,$<,o/third_party/gcc/x86_64)
	touch $@

o/third_party/gcc/x86_64-gcc48/bin/x86_64-linux-musl-gcc:	\
		third_party/gcc/x86_64-linux-musl__x86_64-linux-musl__gcc-4.8.5.tar.xz
	mkdir -p o/third_party/gcc/x86_64-gcc48
	$(call untarxz,$<,o/third_party/gcc/x86_64-gcc48)
	touch $@

o/third_party/gcc/x86_64-gcc49/bin/x86_64-linux-musl-gcc:	\
		third_party/gcc/x86_64-linux-musl__x86_64-linux-musl__g++-4.9.4.tar.xz
	mkdir -p o/third_party/gcc/x86_64-gcc49
	$(call untarxz,$<,o/third_party/gcc/x86_64-gcc49)
	touch $@

o/third_party/gcc/arm/bin/arm-linux-musleabi-gcc:		\
		third_party/gcc/x86_64-linux-musl__arm-linux-musleabi__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/arm
	$(call untarxz,$<,o/third_party/gcc/arm)
	touch $@

o/third_party/gcc/aarch64/bin/aarch64-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__aarch64-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/aarch64
	$(call untarxz,$<,o/third_party/gcc/aarch64)
	touch $@

o/third_party/gcc/riscv64/bin/riscv64-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__riscv64-linux-musl__gcc-9.2.0.tar.xz
	mkdir -p o/third_party/gcc/riscv64
	$(call untarxz,$<,o/third_party/gcc/riscv64)
	touch $@

o/third_party/gcc/mips/bin/mips-linux-musl-gcc:			\
		third_party/gcc/x86_64-linux-musl__mips-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/mips
	$(call untarxz,$<,o/third_party/gcc/mips)
	touch $@

o/third_party/gcc/mipsel/bin/mipsel-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__mipsel-linux-musl__g++-9.2.0.tar.xz
	mkdir -p o/third_party/gcc/mipsel
	$(call untarxz,$<,o/third_party/gcc/mipsel)
	touch $@

o/third_party/gcc/mips64/bin/mips64-linux-musl-gcc:		\
		third_party/gcc/2/x86_64-linux-musl__mips64-linux-musl__g++-9.4.0.tar.xz
	mkdir -p o/third_party/gcc/mips64
	$(call untarxz,$<,o/third_party/gcc/mips64)
	touch $@

o/third_party/gcc/mips64el/bin/mips64el-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__mips64el-linux-musl__gcc-5.3.0.tar.xz
	mkdir -p o/third_party/gcc/mips64el
	$(call untarxz,$<,o/third_party/gcc/mips64el)
	touch $@

o/third_party/gcc/s390x/bin/s390x-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__s390x-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/s390x
	$(call untarxz,$<,o/third_party/gcc/s390x)
	touch $@

o/third_party/gcc/microblaze/bin/microblaze-linux-musl-gcc:	\
		third_party/gcc/x86_64-linux-musl__microblaze-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/microblaze
	$(call untarxz,$<,o/third_party/gcc/microblaze)
	touch $@

o/third_party/gcc/powerpc/bin/powerpc-linux-musl-gcc:		\
		third_party/gcc/x86_64-linux-musl__powerpc-linux-musl__g++-7.2.0.tar.xz
	mkdir -p o/third_party/gcc/powerpc
	$(call untarxz,$<,o/third_party/gcc/powerpc)
	touch $@

o/third_party/gcc/powerpc64le/bin/powerpc64le-linux-musl-gcc:	\
		third_party/gcc/2/x86_64-linux-musl__powerpc64le-linux-musl__g++-9.2.0.tar.xz
	mkdir -p o/third_party/gcc/powerpc64le
	$(call untarxz,$<,o/third_party/gcc/powerpc64le)
	touch $@

# The cross toolchains target Linux with musl, so they need their own
# config.h rather than the host's. It's made by running the configure
# probes with the x86_64 musl toolchain, inside blink if needed.
o/musl/config.h:							\
		configure						\
		config.h.in						\
		$(wildcard tool/config/*.c)				\
		o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc	\
		$(VM)
	@mkdir -p $(@D)
	env -u CFLAGS -u CPPFLAGS -u LDFLAGS				\
	  CC="$(strip $(VM) o/third_party/gcc/x86_64/bin/x86_64-linux-musl-gcc) -static" \
	  CONFIG_RUNNER="$(VM)" CONFIG_OUT=$(@D) ./configure >$(@D)/configure.out 2>&1 || \
	  { cat $(@D)/configure.out; exit 1; }
