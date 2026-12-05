# build/config.mk - settings shared by build/Makefile.host and build/Makefile.ps3.
#
# Paths are derived from the location of this file, so the makefiles work when
# invoked as "make -f build/Makefile.host" from the repository root and also
# from another directory with an explicit -f.

# e.g. "build" when invoked as "make -f build/Makefile.host"
BUILD_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_DIR  := $(BUILD_DIR)/..
OUT_DIR   := $(BUILD_DIR)/out
OBJ_DIR   := $(OUT_DIR)/obj
SRC_DIR   := $(REPO_DIR)/src
ENET_DIR  := $(REPO_DIR)/vendor/AC/source/enet

# ---------------------------------------------------------------------------
# What the dedicated server is made of
# ---------------------------------------------------------------------------
# The same object list the upstream Makefile uses for its SUPPORTED server target
# ("make server" in source/src/Makefile compiles exactly these with
# -DSTANDALONE), i.e. the server is the engine minus renderer, client, audio and
# bot AI.  Note that main() for this configuration lives in server.cpp, not in
# main.cpp: main.cpp is the client.
SERVER_SRCS := crypto log protocol serverms server stream tools wizard

# Bundled ENet 1.3.6 (vendor/AC/source/enet).  unix.c and win32.c are both
# compiled everywhere; ENet guards them internally per platform.
ENET_SRCS := callbacks compress host list packet peer protocol unix win32

# -DSTANDALONE is what upstream uses to select the dedicated-server build; the
# platform layer defines "PS3" additionally (see build/Makefile.ps3).
DEFINES := -DSTANDALONE

INCLUDES := -I$(SRC_DIR) -I$(SRC_DIR)/bot -I$(ENET_DIR)/include

SERVER_OBJS := $(addprefix $(OBJ_DIR)/,$(addsuffix .o,$(SERVER_SRCS)))
ENET_OBJS   := $(addprefix $(OBJ_DIR)/enet_,$(addsuffix .o,$(ENET_SRCS)))

# ---------------------------------------------------------------------------
# PS3 side (build/Makefile.ps3)
# ---------------------------------------------------------------------------
# Title ID and install layout, see docs/packaging.md / docs/server-port.md.
# A title ID is nine characters: ACPS30002 is the dedicated server, ACPS30001
# the client (the old ACPS300001 here was ten characters and matched no
# directory on a console).
PS3_TITLE_ID    ?= ACPS30002
PS3_APP_ID      ?= ACPS30001
PS3_INSTALL_DIR := /dev_hdd0/game/$(PS3_TITLE_ID)/USRDIR

# ---------------------------------------------------------------------------
# PSL1GHT environment
# ---------------------------------------------------------------------------
# The layout the prebuilt ps3dev SDK inside the WSL2 distro `ps3dev` actually
# has (docs/build-ps3.md §3): PS3DEV is the install root, PSL1GHT lives in the
# same prefix, and ps3libraries/portlibs are under $PS3DEV/portlibs/ppu.
# Override on the command line for another tree:
#
#   make -f build/Makefile.ps3 PS3DEV=/usr/local/ps3dev \
#        PSL1GHT=/usr/local/ps3dev PS3LIB=/usr/local/ps3dev/portlibs/ppu
PS3DEV   ?= /opt/ps3dev
PSL1GHT  ?= $(PS3DEV)
PS3LIB   ?= $(PS3DEV)/portlibs/ppu
PPU_PREFIX ?= $(PS3DEV)/ppu/bin/ppu-

PS3_PPU_GCC  := $(PPU_PREFIX)gcc
PS3_PPU_GXX  := $(PPU_PREFIX)g++
PS3_PPU_AR   := $(PPU_PREFIX)ar
PS3_PPU_NM   := $(PPU_PREFIX)nm
PS3_PPU_OBJDUMP := $(PPU_PREFIX)objdump
PS3_FSELF    ?= $(PS3DEV)/bin/fself
PS3_MAKE_SELF_NPDRM ?= $(PS3DEV)/bin/make_self_npdrm
# sprxlinker: fills .lib.stub num_func so the loader resolves our imports
# (W4-A; see the ELF -> SELF block in build/Makefile.ps3 and
# docs/rpcs3-testing.md §3.6).  Shipping a SELF that skipped it crashes in the
# first imported call (newlib sbrk -> sysSpinlockInitialize).
PS3_SPRX     ?= $(PS3DEV)/bin/sprxlinker

# Outputs: an ELF and its signed SELF, in their own directory so that the host
# build's build/out/ac_server.exe is never confused with them.
PS3_OUT_DIR  := $(OUT_DIR)/ps3
PS3_OBJ_DIR  := $(PS3_OUT_DIR)/obj
PS3_LIB_DIR  := $(PS3_OUT_DIR)/lib
PS3_ELF      := $(PS3_OUT_DIR)/ac_server.elf
PS3_SELF     := $(PS3_OUT_DIR)/ac_server.self
# NPDRM-signed SELF (self type 8 + content-id block) for the PKG EBOOT
PS3_NPDRM_SELF := $(PS3_OUT_DIR)/ac_server.npdrm.self
PS3_CONTENT_ID := UP0001-ACPS30002_00-0000000000000000
# sprxlinked copy of the ELF: what actually gets signed (see Makefile.ps3)
PS3_SPRX_ELF := $(PS3_OUT_DIR)/ac_server.sprx.elf
PS3_ENET_LIB := $(PS3_LIB_DIR)/libenet.a

# ENet-on-LV2 compatibility overlay (headers + the sin_len/sendmsg/close/errno
# wrappers).  See scripts/enet-ps3-compat/README.md.
PS3_ENET_COMPAT := $(REPO_DIR)/scripts/enet-ps3-compat

SHA256 ?= sha256sum
