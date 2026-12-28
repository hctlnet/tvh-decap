# tvh-decap: the stages as a static library, plugins as shared libraries, and
# decap-run to run them over captures. The library needs nothing but libc.
VERSION := 0.10.0
CC      ?= cc
OPT     ?= -O2 -g
# position independent: the library goes into executables built as PIE
CFLAGS  := $(OPT) -std=gnu11 -fPIC -Wall -Wextra -Werror -Wmissing-prototypes -Iinclude -Isrc
BUILD   ?= build
PREFIX  ?= /usr/local

SRC := $(wildcard src/*.c)
OBJ := $(SRC:src/%.c=$(BUILD)/%.o)

all: $(BUILD)/decap-run plugins

$(BUILD)/%.o: src/%.c $(wildcard src/*.h) include/tvh_decap.h include/tvh_decap_host.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/libtvhdecap.a: $(OBJ)
	$(AR) rcs $@ $^

$(BUILD)/decap-run: tools/decap-run.c $(BUILD)/libtvhdecap.a
	$(CC) $(CFLAGS) -o $@ $< $(BUILD)/libtvhdecap.a -ldl

# A plugin is a directory in plugins/: all its .c files and what it uses of
# the library make one shared library, with nothing visible but
# tvh_decap_stages() - by plugins/plugin.map, which also hides what a library
# linked in statically has (libdvbdab's symbols, unique ones among them,
# would be shared with any other copy in the process)
PLUGINS    := rtp-mpa sap t2mi
PLUGIN_LIB := src/stage_util.c src/crc32.c
PLUGIN_MAP := plugins/plugin.map
# symbols a plugin does not bring are an error (not with sanitizers: theirs come at run time)
PLUGIN_LD  ?= $(if $(findstring sanitize,$(OPT)),,-Wl,-z,defs)

# what is built for the prefix (the directory of ext's commands, the
# pkg-config file) is built again when the prefix changes: the stamp changes
# only then
$(BUILD)/prefix.stamp: FORCE
	@mkdir -p $(BUILD)
	@echo '$(PREFIX)' | cmp -s - $@ || echo '$(PREFIX)' > $@
FORCE:

# the external commands of ext: the executable files of one directory
PLUGINS    += ext
EXTDIR     := $(PREFIX)/libexec/tvh-decap/ext
$(BUILD)/plugins/ext.so: PLUGIN_FLAGS := -DDECAP_EXT_DIR='"$(EXTDIR)"'
$(BUILD)/plugins/ext.so: PLUGIN_LIBS  := -lpthread
$(BUILD)/plugins/ext.so: $(BUILD)/prefix.stamp

# DVB-NIP: files sent with FLUTE, some of them packed with zlib
PLUGINS    += nip
$(BUILD)/plugins/nip.so: PLUGIN_SRC  := src/tsmux.c
$(BUILD)/plugins/nip.so: PLUGIN_LIBS := -lz -pthread

# the pid-ts stage of t2mi descrambles a BISS PID with libdvbcsa (the key
# is given to the stage; it is not found). The library installs under
# /usr/local without a pkg-config file on most systems.
CSA_PREFIX ?= /usr/local
$(BUILD)/plugins/t2mi.so: PLUGIN_FLAGS := -I$(CSA_PREFIX)/include
$(BUILD)/plugins/t2mi.so: PLUGIN_LIBS  := -L$(CSA_PREFIX)/lib -ldvbcsa

# the DAB stages need libdvbdab (with its pugixml and zlib): built when
# DVBDAB names the prefix it is installed in
ifneq ($(DVBDAB),)
PLUGINS    += dab
# what the library needs to be linked with is in its pkg-config file (more
# when it was built with its transcoder), whatever prefix that was made for
DVBDAB_LIBS := $(shell PKG_CONFIG_PATH=$(DVBDAB)/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config \
                 --define-variable=prefix=$(DVBDAB) --libs dvbdab) -lm
$(BUILD)/plugins/dab.so: PLUGIN_FLAGS := -I$(DVBDAB)/include
$(BUILD)/plugins/dab.so: PLUGIN_LIBS  := $(DVBDAB_LIBS)
endif

# rtp-av: H.264 and Opus in RTP; the Opus decoder and the AAC encoder of
# libavcodec (AV_LIBS: how to link it, AV_CFLAGS: its headers)
ifneq ($(AV_LIBS),)
PLUGINS    += rtp-av
$(BUILD)/plugins/rtp-av.so: PLUGIN_FLAGS := $(AV_CFLAGS)
$(BUILD)/plugins/rtp-av.so: PLUGIN_SRC   := src/rtp.c src/tsmux.c
$(BUILD)/plugins/rtp-av.so: PLUGIN_LIBS  := $(AV_LIBS) -lm
endif

plugins: $(PLUGINS:%=$(BUILD)/plugins/%.so)

.SECONDEXPANSION:
$(BUILD)/plugins/%.so: $$(wildcard plugins/$$*/*.c) $$(wildcard plugins/$$*/*.h) $(PLUGIN_LIB) $(PLUGIN_MAP) $(wildcard src/*.c) $(wildcard src/*.h) include/tvh_decap.h
	@mkdir -p $(BUILD)/plugins
	$(CC) $(CFLAGS) -Iplugins/$* $(PLUGIN_FLAGS) -fPIC -fvisibility=hidden -shared -o $@ \
		$(wildcard plugins/$*/*.c) $(PLUGIN_LIB) $(PLUGIN_SRC) $(PLUGIN_LIBS) $(PLUGIN_LD) \
		-Wl,--version-script=$(PLUGIN_MAP)

# What tvheadend does today, to compare the stages with (test/run.sh): the
# reference programs call its functions the way its sub-mux input does.
# test/orig has the files of tvheadend that this project changed or moved.
REFS    := ref-chain ref-isi ref-gse ref-t2mi
REF_SRC := test/orig/ip_ts.c test/orig/rtp_mpa.c test/orig/t2mi.c test/gse_bbframes.c \
           src/bbframe.c src/mpe.c src/gse.c src/crc32.c
REF_INC := -Itest/orig -Itest -Isrc
refs: $(REFS:%=$(BUILD)/%)

$(REFS:%=$(BUILD)/%): $(BUILD)/ref-%: test/ref-%.c $(REF_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(OPT) -std=gnu11 -Wall $(REF_INC) -o $@ $< $(REF_SRC)

ifneq ($(DVBDAB),)
refs: $(BUILD)/ref-dab
$(BUILD)/ref-dab: test/ref-dab.c $(REF_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(OPT) -std=gnu11 -Wall -I$(DVBDAB)/include $(REF_INC) -o $@ $< $(REF_SRC) $(DVBDAB_LIBS)
endif

$(BUILD)/iq-source: test/iq-source.c $(BUILD)/libtvhdecap.a
	$(CC) $(OPT) -std=gnu11 -Wall -Wextra -Werror -Iinclude -o $@ $< $(BUILD)/libtvhdecap.a

$(BUILD)/gs-plain: test/gs-plain.c $(BUILD)/libtvhdecap.a
	$(CC) $(OPT) -std=gnu11 -Wall -Wextra -Werror -Iinclude -o $@ $< $(BUILD)/libtvhdecap.a

# the parsers by themselves, with input made for a case (their headers are
# those of the library inside)
UNITS := gse-bounds mpe-pointer gs-loss gse-gap gs-order gs-kind bbf-crc gse-fsum gse-hub addr-options ip-kind rtp-numbers
$(UNITS:%=$(BUILD)/%): $(BUILD)/%: test/%.c $(BUILD)/libtvhdecap.a $(wildcard src/*.h)
	$(CC) $(OPT) -std=gnu11 -Wall -Wextra -Werror -Iinclude -Isrc -o $@ $< $(BUILD)/libtvhdecap.a

# the TS of rtp-av, with a stand-in for its codecs: also where libavcodec is missing
$(BUILD)/rtp-av: test/rtp-av.c $(wildcard plugins/rtp-av/*.[ch]) $(BUILD)/libtvhdecap.a
	$(CC) $(OPT) -std=gnu11 -Wall -Wextra -Werror -Iinclude -Isrc -Iplugins/rtp-av -o $@ $< \
		plugins/rtp-av/rtp_av.c plugins/rtp-av/rav_clock.c $(BUILD)/libtvhdecap.a -lm

# parts of nip for which a whole test stream would take too long
$(BUILD)/nip-parts: test/nip-parts.c $(wildcard plugins/nip/*.[ch]) $(BUILD)/libtvhdecap.a
	$(CC) $(OPT) -std=gnu11 -Wall -Wextra -Werror -Iinclude -Isrc -Iplugins/nip -o $@ $< \
		plugins/nip/hls.c plugins/nip/mp4.c plugins/nip/nipstore.c $(BUILD)/libtvhdecap.a -pthread

check: all refs $(BUILD)/iq-source $(BUILD)/gs-plain $(BUILD)/rtp-av $(BUILD)/nip-parts $(UNITS:%=$(BUILD)/%)
	test/run.sh $(BUILD) $(CASES)
	test/plugins.sh $(BUILD)
	$(BUILD)/iq-source
	$(BUILD)/gs-plain
	$(BUILD)/rtp-av
	$(BUILD)/nip-parts
	for t in $(UNITS); do $(BUILD)/$$t || exit 1; done

# The library, its two headers, a pkg-config file, the plugins and decap-run
# under $(DESTDIR)$(PREFIX). A host finds the plugins it was built for in
# the directory the pkg-config file names (plugindir)
PLUGINDIR := $(PREFIX)/lib/tvh-decap/plugins

$(BUILD)/tvh-decap.pc: Makefile $(BUILD)/prefix.stamp
	@mkdir -p $(BUILD)
	@printf '%s\n' 'prefix=$(PREFIX)' 'libdir=$${prefix}/lib' 'includedir=$${prefix}/include/tvh-decap' \
	  'plugindir=$(PLUGINDIR)' '' 'Name: tvh-decap' \
	  'Description: stages that unpack one kind of stream into another' 'Version: $(VERSION)' \
	  'Libs: -L$${libdir} -ltvhdecap -ldl' 'Cflags: -I$${includedir}' > $@

install: all $(BUILD)/tvh-decap.pc
	install -d $(DESTDIR)$(PREFIX)/lib/pkgconfig $(DESTDIR)$(PREFIX)/include/tvh-decap \
	  $(DESTDIR)$(PLUGINDIR) $(DESTDIR)$(PREFIX)/bin
	install -m 644 $(BUILD)/libtvhdecap.a $(DESTDIR)$(PREFIX)/lib/
	install -m 644 include/tvh_decap.h include/tvh_decap_host.h $(DESTDIR)$(PREFIX)/include/tvh-decap/
	install -m 644 $(BUILD)/tvh-decap.pc $(DESTDIR)$(PREFIX)/lib/pkgconfig/
	install -m 755 $(PLUGINS:%=$(BUILD)/plugins/%.so) $(DESTDIR)$(PLUGINDIR)/
	install -m 755 $(BUILD)/decap-run $(DESTDIR)$(PREFIX)/bin/

clean:
	rm -rf $(BUILD)

.PHONY: all plugins refs check install clean FORCE
