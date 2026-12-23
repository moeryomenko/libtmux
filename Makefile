VERSION := 0.1.0
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
CFLAGS ?= -O2 -Wall -Wextra

SONAME := libtmux.so.$(firstword $(subst ., ,$(VERSION)))
SO := libtmux.so.$(VERSION)
SRC := $(wildcard src/*.c vendor/imsg/*.c)
OBJ := $(SRC:%.c=build/%.o)
EXAMPLES := $(patsubst examples/%.c,build/examples/%,$(wildcard examples/*.c))
LIBS := build/libtmux.a build/libtmux.so

.PHONY: all examples check install clean FORCE
all: $(LIBS) build/libtmux.pc
examples: $(EXAMPLES)

build/%.o: %.c Makefile
	@mkdir -p $(@D)
	$(CC) -Iinclude -Isrc -Ivendor/imsg $(CPPFLAGS) $(CFLAGS) -std=c17 -fPIC -fvisibility=hidden -MMD -MP -c $< -o $@

ifeq ($(strip $(wildcard src/*.c)),)
$(LIBS) build/$(SO): missing-source
.PHONY: missing-source
missing-source:
	@echo "Implement libtmux in src/*.c first" >&2; exit 1
endif

build/libtmux.a: $(OBJ)
	$(RM) $@
	$(AR) rcs $@ $^

build/$(SO): $(OBJ)
	$(CC) $(LDFLAGS) -shared -Wl,-soname,$(SONAME) -Wl,-z,defs -o $@ $^ $(LDLIBS)

build/$(SONAME): build/$(SO)
	ln -sfn $(SO) $@

build/libtmux.so: build/$(SONAME)
	ln -sfn $(SONAME) $@

build/libtmux.pc: libtmux.pc.in Makefile FORCE
	@mkdir -p $(@D)
	@sed -e 's|@VERSION@|$(VERSION)|g' -e 's|@PREFIX@|$(PREFIX)|g' \
	     -e 's|@LIBDIR@|$(LIBDIR)|g' -e 's|@INCLUDEDIR@|$(INCLUDEDIR)|g' $< > $@.tmp
	@cmp -s $@.tmp $@ && rm -f $@.tmp || mv -f $@.tmp $@

build/examples/%: examples/%.c include/tmux.h build/libtmux.so Makefile
	@mkdir -p $(@D)
	$(CC) -Iinclude $(CPPFLAGS) $(CFLAGS) -std=c17 $< $(LDFLAGS) -Lbuild -ltmux $(LDLIBS) -o $@

check: examples
check: private override DESTDIR := $(CURDIR)/build/stage
install check: all
	$(if $(filter check,$@),$(RM) -r "$(DESTDIR)")
	install -Dm644 include/tmux.h "$(DESTDIR)$(INCLUDEDIR)/tmux.h"
	install -Dm644 build/libtmux.pc "$(DESTDIR)$(PKGCONFIGDIR)/libtmux.pc"
	install -Dm644 build/libtmux.a "$(DESTDIR)$(LIBDIR)/libtmux.a"
	install -Dm755 build/$(SO) "$(DESTDIR)$(LIBDIR)/$(SO)"
	ln -sfn $(SO) "$(DESTDIR)$(LIBDIR)/$(SONAME)"
	ln -sfn $(SONAME) "$(DESTDIR)$(LIBDIR)/libtmux.so"
	$(if $(filter check,$@),sh tests/check.sh "$(DESTDIR)" "$(PKGCONFIGDIR)" "$(LIBDIR)")

clean:
	$(RM) -r build

-include $(OBJ:.o=.d)
