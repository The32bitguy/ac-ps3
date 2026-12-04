#---------------------------------------------------------------------------------
# ac-ps3 ps3gl sample -- builds the *unmodified* ps3gl sources from
# vendor/samples/ps3gl-xash together with a tiny standalone main().
#
#   export PS3DEV=/usr/local/ps3dev PSL1GHT=$PS3DEV
#   export PATH=$PATH:$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin
#   make            -> acps3-ps3gl-tri.elf + acps3-ps3gl-tri.self
#
# PS3GL_DIR points at the ps3gl sources; override it to build against a
# different checkout, e.g. the port's own src/ps3gl later on.
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(PSL1GHT)),)
$(error "Please set PSL1GHT in your environment. export PSL1GHT=<path>")
endif

PS3GL_DIR ?= $(abspath $(CURDIR)/../../../vendor/samples/ps3gl-xash)

include $(PSL1GHT)/ppu_rules

TARGET		:=	acps3-ps3gl-tri
BUILD		:=	build
SOURCES		:=	source
INCLUDES	:=

TITLE		:=	AC-PS3 ps3gl sample
APPID		:=	ACPS3GL001
CONTENTID	:=	UP0001-$(APPID)_00-0000000000000000

#---------------------------------------------------------------------------------
CFLAGS		=	-O2 -Wall -mcpu=cell $(MACHDEP) $(INCLUDE)
CXXFLAGS	=	$(CFLAGS)
LDFLAGS		=	$(MACHDEP) -Wl,-Map,$(notdir $@).map

# rsx/gcm_sys/sysutil/io/lv2/rt/m: everything RSX bring-up and ps3gl need.
LIBS		:=	-lrsx -lgcm_sys -lsysutil -lio -lrt -llv2 -lm
LIBDIRS		:=

# ps3gl translation units (identical file list to ps3gl-xash/wscript).
PS3GL_SRCS	:=	ps3gl_colors.c ps3gl_draw.c ps3gl_glapi.c ps3gl_main.c \
			ps3gl_matrices.c ps3gl_shaders.c ps3gl_states.c \
			ps3gl_textures.c ps3gl_vertices.c

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------
export OUTPUT	:=	$(CURDIR)/$(TARGET)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) $(PS3GL_DIR)
export DEPSDIR	:=	$(CURDIR)/$(BUILD)
export BUILDDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c))) $(PS3GL_SRCS)
CPPFILES	:=
sFILES		:=
SFILES		:=

ifeq ($(strip $(CPPFILES)),)
	export LD	:=	$(CC)
else
	export LD	:=	$(CXX)
endif

export OFILES	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(sFILES:.s=.o) $(SFILES:.S=.o)

export INCLUDE	:=	$(foreach dir,$(INCLUDES), -I$(CURDIR)/$(dir)) \
			-I$(PS3GL_DIR) -I$(PS3GL_DIR)/include \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			$(LIBPSL1GHT_INC) -I$(CURDIR)/$(BUILD)
export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib) $(LIBPSL1GHT_LIB)

.PHONY: $(BUILD) clean run ps3gl-check

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(OUTPUT).elf $(OUTPUT).self $(OUTPUT).fake.self

run:
	ps3load $(OUTPUT).self

ps3gl-check:
	@echo "PS3GL_DIR = $(PS3GL_DIR)"
	@ls -1 $(PS3GL_DIR)/ps3gl.h $(PS3GL_DIR)/ps3gl_shader_data.h $(PS3GL_DIR)/include/GL/gl.h

#---------------------------------------------------------------------------------
else

DEPENDS	:=	$(OFILES:.o=.d)

$(OUTPUT).self: $(OUTPUT).elf
$(OUTPUT).elf:	$(OFILES)

-include $(DEPENDS)

endif
