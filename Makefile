# SaberFetch - PS3 file downloader. Modeled on Neon Lounge's Makefile.
# RENAME NOTE: the app name lives in TITLE below and in src/app.h only.
PS3DEV ?= /opt/ps3sdk
PSL1GHT ?= $(PS3DEV)
export PS3DEV PSL1GHT
include $(PSL1GHT)/ppu_rules
TARGET := saberfetch
TITLE := SaberFetch
APPID := DWNL00001
CONTENTID := UP0001-$(APPID)_00-SABERFETCH00001
BUILDDIR := $(CURDIR)/build
PKGFILES := $(CURDIR)/local/package
ICON0 := $(CURDIR)/local/ICON0.PNG
SFOXML := $(CURDIR)/sfo.xml
CPPFLAGS += -Isrc -I$(PORTLIBS)/include/SDL2 -I$(PORTLIBS)/include -I$(PORTLIBS)/include/freetype2 $(LIBPSL1GHT_INC)
CFLAGS += -std=gnu99 -O2 -Wall -Wextra -ffunction-sections -fdata-sections $(MACHDEP)
CPPFLAGS += -MMD -MP
CPPFLAGS += -DSF_PS3 -DSF_NATIVE_DISPLAY
LDFLAGS += $(LIBPSL1GHT_LIB) -L$(PORTLIBS)/lib -Wl,--gc-sections
LDFLAGS += -Wl,--wrap=gcmGetFlipStatus
LDFLAGS += -Wl,--wrap=sysThreadCreate
LDLIBS := -lSDL2 -lfreetype -lz -lgcm_sys -lrsx -lsysutil -lio -laudio -lrt -llv2 -lm -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lnet -lnetctl -lsysmodule
OBJECTS := $(addprefix $(BUILDDIR)/,main.o fetch_core.o download.o log.o osk.o runtime.o display.o ui.o wait_guard.o system_state.o thread_stack.o)
.PHONY: all pkg host-test
HOST_CURL_LIBS ?= $(shell pkg-config --libs libcurl 2>/dev/null)
all: $(TARGET).self
pkg: $(TARGET).pkg
$(TARGET).elf: $(OBJECTS) Makefile
	$(CC) $(LDFLAGS) $(OBJECTS) $(LDLIBS) -o $@
PACKAGE_ASSETS := $(shell find $(PKGFILES) -type f 2>/dev/null)
$(TARGET).pkg: $(TARGET).self Makefile $(ICON0) $(PACKAGE_ASSETS) $(SFOXML)
$(filter-out ,$(PACKAGE_ASSETS)): ;
$(BUILDDIR)/%.o: src/%.c Makefile
	mkdir -p $(BUILDDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
host-test:
	mkdir -p build
	gcc -std=c99 -Wall -Wextra -Werror -Isrc tests/test_fetch.c src/fetch_core.c -o build/test_fetch
	./build/test_fetch
	gcc -std=c99 -Wall -Wextra -Werror -Isrc -DSF_HOST tests/test_engine.c src/download.c src/fetch_core.c src/log.c $(HOST_CURL_LIBS) -lpthread -o build/test_engine
	@echo "test_engine built (run via tests/run_engine_test.sh with the local range server)"
-include $(OBJECTS:.o=.d)
