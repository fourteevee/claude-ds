# Claude DS - unofficial Claude client for Nintendo DSi (BlocksDS)
# Build: export WONDERFUL_TOOLCHAIN=/opt/wonderful; make

WONDERFUL_TOOLCHAIN ?= /opt/wonderful
BLOCKSDS     ?= $(WONDERFUL_TOOLCHAIN)/thirdparty/blocksds/core
BLOCKSDSEXT  ?= $(WONDERFUL_TOOLCHAIN)/thirdparty/blocksds/external

NAME          := ClaudeDS
GAME_TITLE    := Claude DS
GAME_SUBTITLE := Unofficial Claude client
GAME_AUTHOR   := Homebrew for DSi
# A private icon.local.gif (not in git) replaces the default icon
GAME_ICON     := $(if $(wildcard icon.local.gif),icon.local.gif,icon.gif)

SOURCEDIRS    := source
ARM7ELF       := $(BLOCKSDS)/sys/arm7/main_core/arm7_dswifi.elf
DEFINES       := -DCJSON_NESTING_LIMIT=64
LIBS          := -ldswifi9 -lnds9 -lmbedtls -lmbedx509 -lmbedcrypto
LIBDIRS       := $(BLOCKSDS)/libs/dswifi $(BLOCKSDS)/libs/libnds $(BLOCKSDSEXT)/mbedtls

# See source/wifi_fix.c
LDFLAGS       := -Wl,--wrap=wifi_lwip_update

# Game code KCLE, DSiWare title ID high 00030004 (installable on the DSi Menu)
NDSTOOL_ARGS  := -g KCLE 01 "CLAUDEDS" -u 00030004

include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile
