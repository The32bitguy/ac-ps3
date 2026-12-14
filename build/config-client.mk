# build/config-client.mk - settings for the *client* PS3 build
# (build/Makefile.ps3client).  The dedicated-server half lives in config.mk;
# this file is self-contained so the two wave-2 builds cannot break each other.
#
# Everything is derived from the location of this file, so the makefile works
# from the repository root (make -f build/Makefile.ps3client) and from
# anywhere else with an explicit -f.

# e.g. "build" when invoked as "make -f build/Makefile.ps3client"
BUILD_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
REPO_DIR  := $(BUILD_DIR)/..
# Deliberately NOT build/out/ps3: that directory is shared with the wave-2
# server build (build/Makefile.ps3), and its "clean" target empties it.  The
# client keeps its own tree so the two builds cannot delete each other's
# artefacts.
OUT_DIR   := $(BUILD_DIR)/out/ps3client
OBJ_DIR   := $(OUT_DIR)/obj
SRC_DIR   := $(REPO_DIR)/src
ENET_DIR  := $(REPO_DIR)/vendor/AC/source/enet
ENET_COMPAT := $(REPO_DIR)/scripts/enet-ps3-compat

# ---------------------------------------------------------------------------
# Toolchain (the prebuilt ps3dev SDK, see docs/build-ps3.md)
# ---------------------------------------------------------------------------
# These are the paths "scripts/wsl.sh -c '...'" + scripts/ps3dev-env.sh
# produce inside the ps3dev WSL distro.  Override on the command line when the
# SDK lives elsewhere (PS3DEV=/usr/local/ps3dev ...).
PS3DEV   ?= /opt/ps3dev
PSL1GHT  ?= $(PS3DEV)
PORTLIBS ?= $(PS3DEV)/portlibs/ppu

PPU_BIN  ?= $(PS3DEV)/ppu/bin
PPU_GXX  := $(PPU_BIN)/ppu-g++
PPU_GCC  := $(PPU_BIN)/ppu-gcc
PPU_AR   := $(PPU_BIN)/ppu-ar
PPU_NM   := $(PPU_BIN)/ppu-nm
PPU_OBJDUMP := $(PPU_BIN)/ppu-objdump
# The TOC assertion (`make -f build/Makefile.ps3client verify-toc`, and a
# dependency of every `elf`/`self` build) needs the section table in bytes and
# the symbol table.
PPU_READELF ?= $(PPU_BIN)/ppu-readelf
PPU_SIZE    ?= $(PPU_BIN)/ppu-size
MAKE_SELF   ?= $(PS3DEV)/bin/make_self
MAKE_SELF_NPDRM ?= $(PS3DEV)/bin/make_self_npdrm
FSELF       ?= $(PS3DEV)/bin/fself
# sprxlinker: fills .lib.stub num_func so the loader resolves our imports
# (W4-A; see the `self` recipe in build/Makefile.ps3client and
# docs/rpcs3-testing.md §3.6).  Without it the SELF boots and then jumps into
# 0x7c0802a4 on the first imported call (newlib sbrk -> sysSpinlockInitialize).
SPRX        ?= $(PS3DEV)/bin/sprxlinker

# PSL1GHT headers + libs
PSL1GHT_INC := $(PSL1GHT)/ppu/include
PSL1GHT_LIB := $(PSL1GHT)/ppu/lib
# portlibs (ps3libraries): SDL2, SDL2_image, zlib, png, jpeg, vorbis, ogg...
PORTLIBS_INC := $(PORTLIBS)/include
PORTLIBS_LIB := $(PORTLIBS)/lib

# ---------------------------------------------------------------------------
# What the client is made of
# ---------------------------------------------------------------------------
# Upstream's CLIENT_OBJS list (vendor/AC/source/src/Makefile) -- the engine
# minus nothing: the client links the server code too, because AssaultCube is
# listen-server capable.  main() lives in main.cpp for this configuration.
CLIENT_SRCS := \
	crypto audiomanager autodownload client clientgame clients2c command \
	console docs editing entities http log main menus oggstream openal \
	packetqueue physics ps3input protocol \
	rendercubes rendergl renderhud rendermodel renderparticles rendertext \
	rndmap scoreboard serverms server serverbrowser shadow soundlocation \
	soundscheduler stream texture tools water weapon wizard world worldio \
	worldlight worldocull worldrender zip

BOT_SRCS := bot botmanager bot_ai bot_util bot_waypoint ac_bot ac_bot_ai

# ps3gl is C (the GL 1.1 subset on RSX/GCM); ps3video, ps3shot and ps3audio are
# C too, ps3platform.cpp is the C++ platform layer.
PS3GL_SRCS  := ps3gl_draw ps3gl_glapi ps3gl_list ps3gl_main ps3gl_matrices \
               ps3gl_shaders ps3gl_states ps3gl_textures ps3gl_vertices
# ps3video is the RSX/display layer; ps3shot is the in-guest frame dump
# (src/ps3shot.c) the client polls every frame.  Both are plain C at src/*.c
# and share the ps3video_%.o rule in build/Makefile.ps3client.
PS3VIDEO_SRCS := ps3video ps3shot
PS3AUDIO_SRCS := ps3audio ps3audio_device
PS3AUDIO_SRCS += music_pump music_ogg ps3music_spu
PS3PLATFORM_SRCS := ps3platform

ENET_SRCS := callbacks compress host list packet peer protocol unix win32
# scripts/enet-ps3-compat/enet_host_backend.c -- the LV2 UDP back end ENet needs
# (no getifaddrs/inet_pton on LV2, ioctl(FIONBIO) -> SO_NBIO).  Owned by W2-B,
# compiled here so the client links the same back end as the server.
ENET_BACKEND_SRC := $(ENET_COMPAT)/enet_host_backend.c

CLIENT_OBJS   := $(addprefix $(OBJ_DIR)/client_,$(addsuffix .o,$(CLIENT_SRCS)))
BOT_OBJS      := $(addprefix $(OBJ_DIR)/bot_,$(addsuffix .o,$(BOT_SRCS)))
PS3GL_OBJS    := $(addprefix $(OBJ_DIR)/ps3gl_,$(addsuffix .o,$(PS3GL_SRCS)))
PS3VIDEO_OBJS := $(addprefix $(OBJ_DIR)/ps3video_,$(addsuffix .o,$(PS3VIDEO_SRCS)))
PS3AUDIO_OBJS := $(addprefix $(OBJ_DIR)/ps3audio_,$(addsuffix .o,$(PS3AUDIO_SRCS)))
PS3PLAT_OBJS  := $(addprefix $(OBJ_DIR)/plat_,$(addsuffix .o,$(PS3PLATFORM_SRCS)))
ENET_OBJS     := $(addprefix $(OBJ_DIR)/enet_,$(addsuffix .o,$(ENET_SRCS)))
ENET_BACKEND_OBJ := $(OBJ_DIR)/enetbe_enet_host_backend.o

ALL_OBJS := $(CLIENT_OBJS) $(BOT_OBJS) $(PS3GL_OBJS) $(PS3VIDEO_OBJS) \
            $(PS3AUDIO_OBJS) $(PS3PLAT_OBJS) $(ENET_OBJS) $(ENET_BACKEND_OBJ)

ENET_LIB := $(OUT_DIR)/libenet.a

# ---------------------------------------------------------------------------
# W9: the SPE music decoder (src/ps3audio/spu/, third_party/tremor)
# ---------------------------------------------------------------------------
# The PPU half of the SPE music path is PPU code like any other; the Tremor
# decoder is compiled *for the PPU* as well, because that is the fallback when
# the SPE cannot run or has been latched off -- and using the same decoder on
# both sides is what makes "tremor vs tremor is bit-exact" true (see
# tools/tests/spu_music_test.sh).
#
# The vendored libogg/tremor headers are NOT in the global INCLUDES on purpose:
# they are a different ABI from portlibs' libvorbisfile, which src/openal.cpp
# links against.  Only the objects below see them, and none of those objects
# calls libvorbisfile.

MUSIC_INC := -I$(REPO_DIR)/third_party/tremor -I$(REPO_DIR)/third_party/ogg/include \
             -I$(SRC_DIR)/ps3audio/spu -include $(SRC_DIR)/ps3audio/spu/md_endian.h
# Tremor is linked into the same ELF as portlibs' libvorbis (src/openal.cpp uses
# libvorbisfile), and the two share ~90 global names -- vorbis_synthesis_init,
# oggpack_read, _ilog, mdct_backward, ... -- so a plain link fails with
# "multiple definition".  tremor_prefix.h #defines them all to ac_* and is
# force-included here, on exactly the objects that contain Tremor code (and on
# the SPE image, see scripts/spu/build-spu-music.sh, so the PPE fallback and the
# SPE run identically compiled code).  Genuinely different ABIs otherwise:
# no other object gets these headers.
MUSIC_INC += -include $(SRC_DIR)/ps3audio/spu/tremor_prefix.h
# -Os: the SPE job's sibling, and the PPU fallback only ever runs on the
# failure path; the PPU cost of a decode was never the problem (the *placement*
# was), so smaller is better here.
MUSIC_TREMOR_SRCS := block codebook floor0 floor1 info mapping0 mdct \
                     registry res012 sharedbook synthesis window

MUSIC_TREMOR_OBJS := $(addprefix $(OBJ_DIR)/tremor_,$(addsuffix .o,$(MUSIC_TREMOR_SRCS)))
MUSIC_OGG_OBJS    := $(OBJ_DIR)/oggbitwise.o
# src/ps3audio/spu/music_dec.c: the Tremor-facing decoder wrapper, compiled for
# the PPE here and for the SPE by scripts/spu/build-spu-music.sh.
MUSIC_DEC_OBJ     := $(OBJ_DIR)/music_dec.o
# The SPE image itself: spu-gcc builds it, bin2s embeds it in the PPU ELF.
MUSIC_SPU_ELF := $(OUT_DIR)/spu/spu_music.elf
MUSIC_SPU_OBJ := $(OBJ_DIR)/spu_music_elf.o

BIN2S ?= $(PS3DEV)/bin/bin2s
PPU_AS ?= $(PPU_BIN)/ppu-as

# ALL_OBJS above is a simple (`:=`) assignment, so the music objects have to be
# appended *after* the block above defines them -- listing them in the original
# ALL_OBJS would silently expand to nothing and the link would fail with
# undefined md_* / spu_music_elf.
ALL_OBJS += $(MUSIC_TREMOR_OBJS) $(MUSIC_OGG_OBJS) $(MUSIC_DEC_OBJ) $(MUSIC_SPU_OBJ)


CLIENT_ELF  := $(OUT_DIR)/ac_client.elf
CLIENT_SELF := $(OUT_DIR)/ac_client.self
# NPDRM-signed SELF (self type 8 + content-id block) -- what an installed
# /dev_hdd0/game/<TITLE_ID> entry must be, or the XMB shows "Corrupted Data".
CLIENT_NPDRM_SELF := $(OUT_DIR)/ac_client.npdrm.self
CLIENT_CONTENT_ID := UP0001-ACPS30001_00-0000000000000000
# sprxlinked copy of the ELF: what actually gets signed (see the `self` rule)
CLIENT_SPRX_ELF := $(OUT_DIR)/ac_client.sprx.elf
CLIENT_MAP  := $(OUT_DIR)/ac_client.elf.map

# ---------------------------------------------------------------------------
# Includes
# ---------------------------------------------------------------------------
# ORDER MATTERS: src/ps3gl/include comes first so that platform.h's
#   #include <SDL_opengl.h>  -> src/ps3gl/include/SDL/SDL_opengl.h
#   #include "GL/glext.h"    -> src/ps3gl/include/GL/glext.h
# resolve to the ps3gl drop-in headers instead of any GL the SDK might carry.
# $(BUILD_DIR)/ps3compat is LAST: it only fills the headers PSL1GHT's newlib
# leaves out (syslog.h for src/log.cpp, sys/statvfs.h for src/stream.cpp), so it
# can never shadow a real SDK header.
# src/ps3gl/host must never appear here: it mirrors rsx/rsx.h for the desktop
# null build and would shadow PSL1GHT's real headers.
INCLUDES := \
	-I$(SRC_DIR)/ps3gl/include \
	-I$(SRC_DIR)/ps3gl \
	-I$(SRC_DIR) \
	-I$(SRC_DIR)/bot \
	-I$(SRC_DIR)/ps3audio/include \
	-I$(ENET_DIR)/include \
	-I$(PORTLIBS_INC) \
	-I$(PORTLIBS_INC)/SDL2 \
	-I$(PSL1GHT_INC) \
	-I$(PSL1GHT_INC)/simdmath \
	-I$(BUILD_DIR)/ps3compat

# ---------------------------------------------------------------------------
# Defines / flags
# ---------------------------------------------------------------------------
# PS3                the platform switch every #ifdef in this tree keys on
# ACPS3_PATH_WRAP    ps3platform.h rewrites the stdio call sites so AC's
#                    relative "packages/..." paths land under the install root
#                    (docs/server-port.md, decision A4)
# ACPS3_POSIX_SHIMS  fills clock_gettime()/nanosleep()/sem_timedwait()/
#                    pthread_setname_np() from src/ps3platform.cpp.  PSL1GHT's
#                    newlib leaves them as ENOSYS stubs, and src/tools.cpp's
#                    PS3 semaphore path (W5-A: sem_trywait() + sl_sleep(1))
#                    depends on a *working* nanosleep - without it wait() spins.
#                    The same define is what pulls <errno.h> into tools.cpp
#                    through ps3platform.h's <pthread.h>/<time.h> (the server
#                    build relied on that implicitly).
# HAS_SOCKLEN_T      PSL1GHT already defines socklen_t (ENet, docs/build-ps3.md)
# SOMAXCONN          not in PSL1GHT's <net/socket.h>
DEFINES := -DPS3 -DACPS3_PATH_WRAP -DACPS3_POSIX_SHIMS -DHAS_SOCKLEN_T -DSOMAXCONN=128

# Bring-up diagnostics for the *client* guest (the server's equivalent is
# PS3_BRINGUP_DEBUG in build/Makefile.ps3).  With this on, src/tools.cpp prints
# straight to the LV2 TTY with write(1,...) - no stdio, so nothing can be lost
# to a lock:
#   ACPS3-THR: sl_semaphore/sl_createthread calls (thread bring-up)
#   ACPS3-SEL: the first two ENet select() calls with their nfds            <-
#              this is the runtime proof that ENet no longer hands lv2 a
#              tagged handle (nfds 27, not 0x4000001b)
#   ACPS3-TOD: the first two gettimeofday() calls
# src/server.cpp's PS3 block also needs the two helpers declared, so a client
# build without it does not compile at all (W5-A left one unguarded call there).
# PS3_CLIENT_BRINGUP_DEBUG=0 on the make command line builds the quiet release
# binary.
PS3_CLIENT_BRINGUP_DEBUG ?= 1
ifeq ($(PS3_CLIENT_BRINGUP_DEBUG),1)
    DEFINES += -DACPS3_THREAD_DEBUG
    # one bounded line per frame/timeout from src/clientgame.cpp updateworld():
    # frame counter, curtime, lastmillis, totalmillis, pending `sleep`s
    DEFINES += -DACPS3_CLIENT_LOOP_DEBUG
endif

# UDP boot-log target (src/ps3platform.cpp acps3_bootlog()).  The console sends
# its boot trace FROM itself TO this address, so it must be the *PC* running
# the listener, not the console.  Override on the make command line:
#   make -f build/Makefile.ps3client ACPS3_UDPLOG_IP=192.168.0.3 all
# ACPS3_UDPLOG_PORT likewise (default 18194).  "0" disables the UDP logger.
ifdef ACPS3_UDPLOG_IP
    DEFINES += -DACPS3_UDPLOG_IP=\"$(ACPS3_UDPLOG_IP)\"
endif
ifdef ACPS3_UDPLOG_PORT
    DEFINES += -DACPS3_UDPLOG_PORT=$(ACPS3_UDPLOG_PORT)
endif

# Two symbols src/ps3platform.cpp (wave-2 W2-B, not this task's file) reaches for
# that PSL1GHT does not declare under that name.  They are shimmed here rather
# than edited there, so the two waves do not collide:
#   sys_process_exit()  -> PSL1GHT spells it sysProcessExit()  (sys/process.h)
# Both are listed as open items in docs/renderer-integration.md; delete the
# -D line and the force-include when ps3platform.cpp grows its own spellings.
# (ps3platform.h already macro-wraps lstat() to acps3_lstat(), so nothing is
# needed for it here.)
PLATFORM_COMPAT := -Dsys_process_exit=sysProcessExit

# -fsigned-char: AC's char arithmetic and the wire protocol assume it.
# -mcpu=cell -mhard-float: what ppu_rules would add for the PPU.
# -mminimal-toc: ps3 skill §8.  ppu-gcc has no -mcmodel, so every object reaches
#   globals through signed 16-bit offsets from r2 and the whole EBOOT shares one
#   .got/TOC that must stay under 64 KB.  Without this flag the client's `.got`
#   was 0x15300 (86 784 B) and `ld` silently split the TOC into groups, adding
#   318 `<n>.long_branch.<sym>` r2-switching trampolines -- the skill's "boots
#   to a hang, no XMB return" signature.  With -mminimal-toc each object gets its
#   own TOC anchor, so the global .got holds only what genuinely needs it: the
#   dedicated server, which has always been built this way (build/Makefile.ps3:76
#   PS3_ARCH), links at 0x15a0 with zero trampolines.  Same flag here.
# -fno-strict-aliasing: AC aliases freely (varray/vertex casts).
PPU_ARCH  := -mcpu=cell -mhard-float -mminimal-toc
OPT       ?= -O2
WARN      := -Wall -Wno-unused-variable -Wno-unused-but-set-variable \
             -Wno-format-zero-length -Wno-stringop-truncation -Wno-pointer-sign
CXXFLAGS  := $(OPT) $(PPU_ARCH) $(WARN) -fsigned-char -fno-strict-aliasing
CFLAGS    := $(OPT) $(PPU_ARCH) -w -fsigned-char -fno-strict-aliasing
LDFLAGS   := $(PPU_ARCH) -Wl,-Map,$(CLIENT_MAP) -Wl,--gc-sections -Wl,--no-multi-toc

# ---------------------------------------------------------------------------
# Libraries
# ---------------------------------------------------------------------------
# PSL1GHT: librsx + libgcm_sys (ps3gl/ps3video), sysutil/io (callbacks, pads),
# lv2 + rt (syscalls/time), net (ENet's BSD sockets), audio (cellAudio for
# src/ps3audio), sysmodule, pthread + m from newlib.
PSL1GHT_LIBS := -lrsx -lgcm_sys -lsysutil -lio -lnet -laudio -lsysmodule -lsysfs \
                -lrt -llv2 -lpthread -lm
# portlibs: SDL2 for the window/event layer, SDL2_image for the UI art,
# zlib/png/jpeg for the data formats, vorbis+ogg for the music stream.
PORTLIBS_ORDER := -lSDL2_image -lSDL2 -lpng -ljpeg -lvorbisfile -lvorbis -logg -lz -lm
# mbedtls: AC's crypto_tools/ge25519 glue links against it on the PS3 build
# (portlibs has libmbedtls/libmbedcrypto/libmbedx509).
MBED_LIBS := -lmbedtls -lmbedx509 -lmbedcrypto

CLIENT_LIBS := $(ENET_LIB) -L$(PORTLIBS_LIB) $(PORTLIBS_ORDER) \
               $(MBED_LIBS) -L$(PSL1GHT_LIB) $(PSL1GHT_LIBS)
