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
PS3_TITLE_ID    ?= ACPS300001
PS3_APP_ID      ?= ACPS30001
PS3_INSTALL_DIR := /dev_hdd0/game/$(PS3_TITLE_ID)/USRDIR

# PSL1GHT environment.  Override on the command line if the tree lives
# elsewhere; the defaults are the ones docs/build-ps3.md installs.
PS3DEV   ?= /c/ps3dev
PSL1GHT  ?= $(PS3DEV)/psl1ght
PS3LIB   ?= $(PS3DEV)/ps3libraries
PPU_PREFIX ?= $(PS3DEV)/ppu/bin/ppu-

PS3_PPU_GXX  := $(PPU_PREFIX)g++
PS3_PPU_AR   := $(PPU_PREFIX)ar
PS3_PPU_OBJCOPY := $(PPU_PREFIX)objcopy
PS3_ELF      := $(OUT_DIR)/ac_server.elf
PS3_SELF     := $(OUT_DIR)/ac_server.self
