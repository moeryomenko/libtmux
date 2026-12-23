VERSION := 0.1.0
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
CFLAGS ?= -O2 -Wall -Wextra
PYTHON ?= python3

SONAME := libtmux.so.$(firstword $(subst ., ,$(VERSION)))
SO := libtmux.so.$(VERSION)
SRC := $(wildcard src/*.c vendor/imsg/*.c)
OBJ := $(SRC:%.c=build/%.o)
EXAMPLE_SRC := $(wildcard examples/*.c)
EXAMPLES := $(EXAMPLE_SRC:%.c=build/%)
LIBS := build/libtmux.a build/libtmux.so

C_STANDARD := -std=c17
LIB_COMPILE = $(CC) -Iinclude -Isrc -Ivendor/imsg $(CPPFLAGS) $(CFLAGS) $(C_STANDARD) -fPIC -fvisibility=hidden -MMD -MP
EXAMPLE_COMPILE = $(CC) -Iinclude $(CPPFLAGS) $(CFLAGS) $(C_STANDARD)
TEST_COMPILE = $(CC) $(CFLAGS) $(C_STANDARD) -Iinclude -Isrc

.PHONY: all examples check install clean lsp FORCE
all: $(LIBS) build/libtmux.pc
examples: $(EXAMPLES)

# Pass each source and its quoted compiler command as a pair.
shell_quote = '$(subst ','"'"',$(1))'
lsp_entries = $(foreach file,$(1),$(call shell_quote,$(file)) $(call shell_quote,$(2) -c $(file) -o build/$(file:.c=.o)))
lsp:
	@$(PYTHON) tools/compile_commands.py \
		$(call lsp_entries,$(SRC),$(LIB_COMPILE)) \
		$(call lsp_entries,$(EXAMPLE_SRC),$(EXAMPLE_COMPILE)) \
		$(call lsp_entries,$(wildcard tests/*.c),$(TEST_COMPILE))

build/%.o: %.c Makefile
	@mkdir -p $(@D)
	$(LIB_COMPILE) -c $< -o $@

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
	$(EXAMPLE_COMPILE) $< $(LDFLAGS) -Lbuild -ltmux $(LDLIBS) -o $@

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
