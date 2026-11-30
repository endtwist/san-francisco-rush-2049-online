# game/render/Makefile — renderer lane phase 1.
#   make        -> $(BUILD)/librender.a + $(BUILD)/rdl_dump (tools/render)
# BUILD defaults to $(GC_BUILD_DIR)/render (GC_BUILD_DIR default /tmp/render-build).
HERE  := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ROOT  := $(abspath $(HERE)/../..)
GC_BUILD_DIR ?= /tmp/render-build
BUILD ?= $(GC_BUILD_DIR)/render
CC    ?= cc
CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -ffp-contract=off
SRCS  := $(HERE)/rdl_interp.c $(HERE)/rdl_tmem.c $(HERE)/rdl_mem.c $(HERE)/rdl_obj.c $(HERE)/rdl_util.c $(HERE)/rdl_driver.c $(HERE)/rdl_driver_image.c $(HERE)/rdl_pack.c $(HERE)/rdl_blend.c
# game/track (read-only, another lane): the decompiled LOD select, linked
# into the CLI only for --driver-check
TRK   := $(ROOT)/tools/track/mirror/track_render.c $(ROOT)/tools/track/mirror/track_mem.c
OBJS  := $(patsubst $(HERE)/%.c,$(BUILD)/%.o,$(SRCS))
TOOLS := $(ROOT)/tools/render

all: $(BUILD)/librender.a $(BUILD)/rdl_dump

# rdl_replay: emission-time identity from the decompiled
# scene draw driver. Links the PRODUCTION ported library (gamecore/ported,
# read-only, built into $(GC_BUILD_DIR)/ported) + render_view from
# gamecore/wave2/loop (read-only) + the track lane's scenery-mask hand port.
PORTED  := $(ROOT)/game/runtime
PBUILD  := $(GC_BUILD_DIR)/ported
PLIB    := $(PBUILD)/libgamecore_ported.a
# the call registry, the hand-adapter tables and the shims (test infrastructure): the validation tools dispatch through them
REGLIB  := $(PBUILD)/libgamecore_registry.a
# the hand-written subsystems (the boot layer the ports name): libgamecore.a, linked after the ported library
GCLIB   := $(GC_BUILD_DIR)/lib/libgamecore.a
PHOST   := $(addprefix $(PBUILD)/host/,core/core.o core/test/rdram_mirror.o core/pi_map.o physics/pa_flag_reset.o physics/pa_input_smooth.o physics/pa_pre_sub.o)
PP_CFLAGS := -O2 -std=gnu11 -fwrapv -ffp-contract=off -fno-strict-aliasing -w -I$(PORTED) -I$(ROOT)/game/core -I$(ROOT)/game
W2_F058 := $(ROOT)/game/render/render_view.c

replay: $(BUILD)/rdl_replay

# The registry library carries the render hand adapters (render_adapters.c: 0x8010761C race clock, the two vararg text
# functions) and the production lib game/track via HAND_SRCS, so rdl_live / rdl_frame_oracle do not link $(TRK).
# rdl_live: the ROM's per-frame gfx-task build (frame begin
# 0x800EDDC0, draw 0x800A04C4, end 0x800EDACC) through the production dispatch,
# byte-compared with the ROM's DL / 2D list / pool / OSTask in a dump.
live: $(BUILD)/rdl_live
$(BUILD)/rdl_live.o: $(HERE)/rdl_live.c $(HERE)/rdl_live.h $(PORTED)/pp_rt.h
	@mkdir -p $(BUILD)
	$(CC) -O2 -g -std=gnu11 -ffp-contract=off -Wall -Wextra -Werror -Wno-unused-parameter -I$(HERE) -I$(PORTED) -I$(ROOT)/game/core -I$(ROOT)/game -c -o $@ $<
$(BUILD)/rdl_live: $(TOOLS)/rdl_live.c $(TOOLS)/rdl_live_check.c $(TOOLS)/rdl_live_check.h $(BUILD)/rdl_live.o $(BUILD)/librender.a $(HERE)/rdl.h $(REGLIB) $(PLIB) $(GCLIB) $(PHOST)
	$(CC) -O2 -g -std=gnu11 -ffp-contract=off -Wall -Wextra -Werror -Wno-unused-parameter -I$(HERE) -I$(TOOLS) -I$(PORTED) -I$(ROOT)/game/core -I$(ROOT)/game \
	    -o $@ $(TOOLS)/rdl_live.c $(TOOLS)/rdl_live_check.c $(BUILD)/rdl_live.o $(BUILD)/librender.a $(REGLIB) $(PLIB) $(GCLIB) $(PHOST) -lz -lm -lpthread
$(GCLIB): FORCE
	@$(MAKE) -s -C $(ROOT)/game lib BUILD=$(GC_BUILD_DIR)/lib >/dev/null
$(REGLIB) $(PLIB) $(PHOST): FORCE
	@$(MAKE) -s -C $(PORTED) GC_BUILD_DIR=$(GC_BUILD_DIR) lib $(PHOST) >/dev/null
$(BUILD)/w2_func_8009F058.o: $(W2_F058) $(PORTED)/pp_rt.h
	@mkdir -p $(BUILD)
	$(CC) $(PP_CFLAGS) -c -o $@ $<
$(BUILD)/rdl_replay: $(TOOLS)/rdl_replay.c $(BUILD)/w2_func_8009F058.o $(BUILD)/librender.a $(HERE)/rdl.h $(REGLIB) $(PLIB) $(GCLIB) $(PHOST)
	$(CC) -O2 -g -std=gnu11 -ffp-contract=off -Wall -Wextra -Werror -Wno-unused-parameter -I$(HERE) -I$(PORTED) -I$(ROOT)/game/core -I$(ROOT)/game \
	    -o $@ $(TOOLS)/rdl_replay.c $(BUILD)/w2_func_8009F058.o $(BUILD)/librender.a $(REGLIB) $(PLIB) $(GCLIB) $(PHOST) -lz -lm -lpthread
# rdl_frame_oracle: ROM (mipsi, validation only) vs the
# production C chain for the whole frame build. mipsi is a validation tool and
# never part of the app.
oracle: $(BUILD)/rdl_frame_oracle
$(BUILD)/rdl_frame_oracle: $(TOOLS)/rdl_frame_oracle.c $(BUILD)/rdl_live.o $(BUILD)/librender.a $(HERE)/rdl.h $(REGLIB) $(PLIB) $(GCLIB) $(PHOST) $(PORTED)/test/mipsi.c
	$(CC) -O2 -g -std=gnu11 -ffp-contract=off -Wall -Wextra -Werror -Wno-unused-parameter -I$(HERE) -I$(PORTED) -I$(PORTED)/test -I$(ROOT)/game/core -I$(ROOT)/game \
	    -o $@ $(TOOLS)/rdl_frame_oracle.c $(BUILD)/rdl_live.o $(PORTED)/test/mipsi.c $(BUILD)/librender.a $(REGLIB) $(PLIB) $(GCLIB) $(PHOST) -lz -lm -lpthread
FORCE:

$(BUILD)/%.o: $(HERE)/%.c $(HERE)/rdl.h $(HERE)/rdl_internal.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/librender.a: $(OBJS)
	rm -f $@ && ar rcs $@ $^

$(BUILD)/rdl_dump: $(TOOLS)/rdl_dump.c $(BUILD)/librender.a $(HERE)/rdl.h $(TRK)
	$(CC) $(CFLAGS) -Wno-sign-compare -I$(HERE) -o $@ $(TOOLS)/rdl_dump.c $(TRK) $(BUILD)/librender.a -lz -lm

# test_tmem ( P5): LOADTILE destination wrap vs a direct model of the RDP write order
tmemtest: $(BUILD)/test_tmem
$(BUILD)/test_tmem: $(TOOLS)/test_tmem.c $(BUILD)/librender.a $(HERE)/rdl.h $(HERE)/rdl_internal.h
	$(CC) $(CFLAGS) -Wno-sign-compare -I$(HERE) -o $@ $(TOOLS)/test_tmem.c $(BUILD)/librender.a -lm

# test_objmap_name: object names a draw-driver map carries (the app's live map names records its frame pages need not hold)
objmaptest: $(BUILD)/test_objmap_name
$(BUILD)/test_objmap_name: $(TOOLS)/test_objmap_name.c $(BUILD)/librender.a $(HERE)/rdl.h
	$(CC) $(CFLAGS) -I$(HERE) -o $@ $(TOOLS)/test_objmap_name.c $(BUILD)/librender.a -lz -lm

# test_blend: draw-time interpolation on archived live frame pairs
blendtest: $(BUILD)/test_blend
$(BUILD)/test_blend: $(TOOLS)/test_blend.c $(BUILD)/librender.a $(HERE)/rdl.h $(TRK)
	$(CC) $(CFLAGS) -Wno-sign-compare -I$(HERE) -o $@ $(TOOLS)/test_blend.c $(TRK) $(BUILD)/librender.a -lz -lm

#  P7: mid-point blend vs an independent double-precision reference.
# BLEND_SRC (optional): a (mutated) rdl_blend.c linked ahead of librender.a.
blendmid: $(BUILD)/test_blend_mid
$(BUILD)/test_blend_mid: $(TOOLS)/test_blend_mid.c $(BUILD)/librender.a $(HERE)/rdl.h $(TRK) FORCE
	$(CC) $(CFLAGS) -Wno-sign-compare -I$(HERE) -o $@ $(TOOLS)/test_blend_mid.c $(BLEND_SRC) $(TRK) $(BUILD)/librender.a -lz -lm

clean:
	rm -rf $(BUILD)
.PHONY: all clean replay live oracle tmemtest objmaptest blendtest blendmid FORCE
