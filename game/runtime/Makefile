# game/runtime/Makefile — the production port library and the wave-1 validation builds (,
# : the subsystem layout; this was game/runtime/Makefile).
#
#   make            -> $(BUILD)/libgamecore_ported.a   THE PRODUCTION LIBRARY: the game's functions (ports.mk, the
#                      hand-port sources HAND_SRCS, the native state NATIVE_LIB_DEPS) and the runtime state they need
#                      (pp_rt.c). No call registry: game code calls its functions directly.
#                      and $(BUILD)/libgamecore_registry.a   TEST INFRASTRUCTURE: the call registry by ROM address
#                      (pp_registry.c, registry_prod.c), the hand-adapter tables (hand_adapters.c, hand_discovered.c,
#                      HAND_ADAPTERS), the shim table (shims/) and the loud-stub fallback. The oracles, diffcheck and the
#                      registry checks link it in front of the production library; the runner and the apps do not.
#   make prodlink   -> checks that the production library neither defines nor references a registry symbol
#   make regcheck   -> registry conflict check (tests/oracle/test/regcheck.c + tools/port/regcheck.py)
#   make stubscan   -> $(BUILD)/stubscan: production stub inventory on real dumps
#   make oracle     -> $(BUILD)/oracle    VALIDATION: the wave-1 ports (tests/oracle/sources.mk) +
#                      ROM-in-mipsi fallback + hand-port adapters + the differential oracle
#   make survey     -> $(BUILD)/survey    context discovery tool (tools/port/discover.py)
#   make prodcheck  -> links + runs a production smoke test (unported callee = loud stub)
#   make shimcheck  -> production smoke test of the host shims (shims/, references/boot-and-threads.md)
#   make shimoracle -> $(BUILD)/shim_oracle: ROM-vs-shim differential (validation)
#   make clean
#
# Build lists (checked in; : the tree no longer re-runs the porting-era generators tools/port and
# tools/port2, which stay with gamecore/):
#   ports.mk           PP_PROD_SRCS: the production port sources, tree-relative (was tools/port/merge.py output)
#   registry_prod.c    the production dispatch table (was tools/port/merge.py output); manifest.tsv, merge.log
#   hand_discovered.c  the hand-adapter lanes' registration (was generated here from a glob); HAND_KEYS below
#   ../tests/oracle/sources.mk + registry.c   the wave-1 validation set (was ported/gen/)
# Build outputs go outside the tree: BUILD defaults to $GC_BUILD_DIR/ported or $TMPDIR/game-build/ported
# (the build subdirectory keeps the name `ported`: the runner, the apps and the suites look there).

ROOT    := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
GC      := $(patsubst %/,%,$(dir $(ROOT)))
TESTS   := $(GC)/tests/oracle
# this tree, for the repo tools run from here (regcheck.py; )
export GC_TREE := $(GC)
TMPBASE := $(patsubst %/,%,$(if $(TMPDIR),$(TMPDIR),/tmp))
GCB     := $(if $(GC_BUILD_DIR),$(GC_BUILD_DIR),$(TMPBASE)/game-build)
BUILD   ?= $(GCB)/ported
CC      ?= cc
AR      ?= ar
# gnu11: statement expressions + __attribute__((cleanup)) in generated code.
# -fwrapv: N64 integer overflow wraps. -ffp-contract=off: R4300 has no FMA.
# -fno-strict-aliasing: memcpy-punned float/int in the mirror accessors.
PP_CFLAGS ?= -O2 -std=gnu11 -fwrapv -ffp-contract=off -fno-strict-aliasing -w
PP_CFLAGS += -I$(ROOT) -I$(ROOT)/test -I$(GC)/core -I$(GC)
HOST_CFLAGS ?= -O2 -std=c11 -ffp-contract=off -Wall -Wextra -Wno-unused-parameter -I$(ROOT) -I$(GC)/core -I$(GC)
# hand adapters: gnu11 (lanes may #include hand ports that use statement expressions)
HAND_CFLAGS ?= -O2 -std=gnu11 -fwrapv -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter -I$(ROOT) -I$(GC)/core -I$(GC)
# recording build (PP_TRACE=1 in the environment: tools/refactor/record_access.sh, pp_rt.h); unset = the normal build
ifdef PP_TRACE
PP_CFLAGS += -DPP_TRACE=1
HOST_CFLAGS += -DPP_TRACE=1
HAND_CFLAGS += -DPP_TRACE=1
endif
# per-call recording build (PP_CALLREC=1 in the environment: tools/native/record_calls.py, pp_registry.c); unset = the normal build
ifdef PP_CALLREC
PP_CFLAGS += -DPP_CALLREC=1
HOST_CFLAGS += -DPP_CALLREC=1
HAND_CFLAGS += -DPP_CALLREC=1
endif

# header dependencies: every compile writes <object>.d (-MMD: the headers the source includes, game/native/types.h and the other native
# headers among them), included at the end (after the first target), so a header change rebuilds the objects that include it
DEPFLAGS := -MMD -MP

# ---- the wave-1 validation set (tests/oracle/sources.mk: PP_GEN_SRCS PP_OVR_SRCS, tree-relative) ----------
include $(TESTS)/sources.mk
PORT_SRCS := $(PP_GEN_SRCS) $(PP_OVR_SRCS) tests/oracle/registry.c runtime/pp_registry.c
PORT_OBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(PP_GEN_SRCS) $(PP_OVR_SRCS) tests/oracle/registry.c) $(BUILD)/obj/rt/pp_registry.o $(BUILD)/obj/rt/pp_shadow.o
LIB       := $(BUILD)/libgamecore_ported.a

# ---- the production registry and its ports -------------------------------------------------
# MERGE: the directory with the merged registry's manifest.tsv / merge.log (the suites and xcheck read them)
MERGE     := $(ROOT)
include $(ROOT)/ports.mk
PROD_PORT_OBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(PP_PROD_SRCS))
PROD_REG_OBJ   := $(BUILD)/obj/merge/registry_prod.o

# ---- host shims (references/boot-and-threads.md; owner: shims workstream) -----------------------
# libc/libm/libultra callees of the ports: a shim table consulted by the
# production pp_unported_call (shims/pp_shim_fallback.c) before the
# unchanged loud stub, which is pp_fallback_stub.c compiled under the name
# pp_stub_unported_call. __sinf / __cosf are lib_rom_sinf / lib_rom_cosf (game/native/host.c). SHIM_DEPS: the port
# objects the stand-alone tests link besides libgamecore.a.
# The shim table and the registry thunks of the library routines are harness code (tools/native/harness/shims: test infrastructure, in the registry
# library only); the production fallback (shims/pp_shim_fallback.c) and the table's layout (shims/pp_shims.h) stay here.
HARN := $(GC)/../tools/native/harness
SHIM_GEN_SRCS := $(patsubst $(HARN)/shims/%,%,$(sort $(wildcard $(HARN)/shims/gen/*.c)))
SHIM_SRCS := shims.c lib_thunks.c $(SHIM_GEN_SRCS)
SHIM_OBJS := $(patsubst %.c,$(BUILD)/obj/harness_shims/%.o,$(SHIM_SRCS))
SHIM_FALLBACK_OBJS := $(BUILD)/obj/shims/pp_shim_fallback.o $(BUILD)/obj/rt/pp_fallback_stub_inner.o
SHIM_DEPS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(GC)/physics/pa_flag_reset.c $(GC)/physics/pa_input_smooth.c $(GC)/physics/pa_pre_sub.c)

# hand-port adapters: every <subsystem>/<key>_adapters.c of HAND_ADAPTERS is compiled in
# and its hand_<key>_register() is called by pp_hand_install() through hand_discovered.c (same order as
# HAND_KEYS); <subsystem>/<key>_adapters.mk (optional) adds the hand-port sources the adapters need:
# HAND_SRCS += $(GC)/<dir>/<file>.c. A new lane: add it to HAND_ADAPTERS and to hand_discovered.c.
HAND_ADAPTERS := $(GC)/render/render_adapters.c
# the race clock HUD of the render lane's table (rdl_hud_race_clock) is game code: a production source of its own
HAND_KEYS     := $(patsubst %_adapters.c,%,$(notdir $(HAND_ADAPTERS)))
HAND_DISC     := $(ROOT)/hand_discovered.c
HAND_SRCS := $(GC)/race/race.c $(GC)/race/sim_step.c $(GC)/render/rdl_hud.c
include $(GC)/crash/crash.mk $(GC)/frontend/fe10.mk $(GC)/frontend/playthru.mk \
        $(GC)/render/render_adapters.mk
# the race sources the production library builds with the host flags (they had their adapter files' .mk lists; the race, battle, load and
# frame code is called directly now)
HAND_SRCS += $(GC)/race/branch.c $(GC)/race/replay.c $(GC)/race/race_modes.c $(GC)/race/respawn.c $(GC)/race/race_countdown.c \
             $(GC)/race/race_car_tracked.c $(GC)/race/race_car_snapshot.c $(GC)/race/race_car_reset.c $(GC)/race/race_road_next.c \
             $(GC)/race/race_frame.c $(GC)/race/player_update.c $(GC)/race/drone_catchup.c $(GC)/race/race_state.c \
             $(GC)/race/race_init.c $(GC)/race/stunt_frame.c $(GC)/race/load_frame.c $(GC)/race/trk_edge_near.c \
             $(GC)/race/rf_sound.c $(GC)/race/rf_quad.c $(GC)/race/race_load.c $(GC)/race/race_load_slots_reset.c \
             $(GC)/race/res_slot_release.c
HAND_SRCS := $(sort $(HAND_SRCS))
HAND_DEFS := $(foreach k,$(HAND_KEYS),-DPP_HAND_HAVE_$(k))
# adapter objects: obj/hand/<key>_adapters.o (one directory, as before)
HAND_OBJS := $(BUILD)/obj/hand/hand_adapters.o $(patsubst %.c,$(BUILD)/obj/hand/%.o,$(notdir $(HAND_ADAPTERS)))

# validation-only pieces
VAL_OBJS  := $(BUILD)/obj/rt/pp_fallback_rom.o $(BUILD)/obj/rt/mipsi.o $(BUILD)/obj/rt/oracle.o $(HAND_OBJS) \
             $(BUILD)/obj/gen_hand/hand_discovered.o
# hand ports cross-checked by the hand adapters + the core shim
CORE_SRCS := $(GC)/core/core.c $(GC)/core/test/rdram_mirror.c $(GC)/core/os_shim.c
# the native state (game/native): the globals of the converted functions, the record codec and the native heap. A tree with converted
# functions links them into every program that links the production library (the converted functions name the native globals).
NATIVE_DEPS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(wildcard $(GC)/native/native_layout.c $(GC)/native/layout_callbacks.c $(GC)/native/records.c $(GC)/native/page.c $(GC)/native/heap.c $(GC)/native/mutexes.c $(GC)/native/service_queues.c $(GC)/native/font.c $(GC)/native/res_typed.c $(GC)/native/loaders/nl_map.c $(GC)/native/loaders/nl_arr.c $(GC)/native/loaders/nl_res.c $(GC)/native/loaders/nl_objs.c $(GC)/native/loaders/nl_dl.c $(GC)/native/loaders/nl_formats.c $(GC)/native/res_fill.c $(GC)/native/host.c $(GC)/native/audio_task.c $(GC)/native/loaders/nl_save.c $(GC)/native/loaders/nl_samplebank.c $(GC)/native/loaders/nl_samplebank_global.c $(GC)/boot/title_pos_calc.c $(GC)/boot/viewport_setup.c $(GC)/input/pad_host_read.c $(GC)/native/app.c))
# The switch: the native state is the game's memory, so its code is part of the production library (the programs that link it no longer name these
# objects; the two boot files are also in libgamecore.a: a duplicate object is dropped by the app's merge). The harness and the production-link programs below still list NATIVE_DEPS: an object named on the
# command line is taken from there and the archive member of the same file is never pulled.
NATIVE_LIB_DEPS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(wildcard $(GC)/native/native_layout.c $(GC)/native/layout_callbacks.c $(GC)/native/platform.c $(GC)/native/hw.c $(GC)/native/records.c $(GC)/native/page.c $(GC)/native/heap.c $(GC)/native/mutexes.c $(GC)/native/service_queues.c $(GC)/native/font.c $(GC)/native/res_typed.c $(GC)/native/loaders/nl_map.c $(GC)/native/loaders/nl_arr.c $(GC)/native/loaders/nl_res.c $(GC)/native/loaders/nl_objs.c $(GC)/native/loaders/nl_dl.c $(GC)/native/loaders/nl_formats.c $(GC)/native/res_fill.c $(GC)/native/host.c $(GC)/native/audio_task.c $(GC)/native/loaders/nl_save.c $(GC)/native/loaders/nl_samplebank.c $(GC)/native/loaders/nl_samplebank_global.c $(GC)/boot/title_pos_calc.c $(GC)/boot/viewport_setup.c $(GC)/input/pad_host_read.c $(GC)/native/app.c))
# the C library, libm, gu and formatter routines as native code (native/lib.h): linked with every native object set
NATIVE_LIB_SRCS := native/libc.c native/libm.c native/gu.c native/vsprintf.c
NATIVE_DEPS += $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(addprefix $(GC)/,$(NATIVE_LIB_SRCS)))
NATIVE_LIB_DEPS += $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(addprefix $(GC)/,$(NATIVE_LIB_SRCS)))
# the data sections of the code images into the native model (boot: data_section.h)
NATIVE_DEPS += $(BUILD)/host/native/data_section.o
NATIVE_LIB_DEPS += $(BUILD)/host/native/data_section.o
# the live memory view and the stack cells (tools/native/harness/n64_live_view.c): test and export code. The harness programs link it with NATIVE_DEPS,
# the registry library (test infrastructure) carries it for the others; the production library has none of it
LIVE_VIEW_OBJ := $(BUILD)/host/harness/n64_live_view.o
NATIVE_DEPS += $(LIVE_VIEW_OBJ)
# the serializer and the address map (tools/native/harness/n64_ser.c): test and export code, linked the same way; linking it sets n64_ser_hooks
SER_OBJ := $(BUILD)/host/harness/n64_ser.o
NATIVE_DEPS += $(SER_OBJ)
HOST_OBJS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(HAND_SRCS) $(CORE_SRCS))
# the wave-1 oracle program: the ports are native functions, so it links the production libraries behind its own objects (the platform kernel of
# libgamecore_ported.a replaces the reference kernel os_shim.c; the host core without it, with the PI map)
ORACLE_HOST_OBJS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(HAND_SRCS) $(GC)/core/core.c $(GC)/core/test/rdram_mirror.c $(GC)/core/pi_map.c)
GCLIB := $(GCB)/lib/libgamecore.a

# the production link of the stand-alone programs (regcheck, prodcheck, stubscan, shimcheck): what tools/playable/run links with the library:
# the boot spine (hand-written, libgamecore.a), the host core without the reference kernel (os_shim.c), and the platform kernel
# (platform.c, hw.c: also in the library; the object named on the command line wins)
BOOT_NAMES := boot_os boot_pak boot_pfs boot_pfs_rom boot_res boot_spine boot_inflate boot_sched boot_libultra boot_vi boot_gfx boot_frontend boot_menu boot_players boot_mode boot_adapters boot_online online_link online_demo
PROD_LINK_DEPS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(addprefix $(GC)/boot/,$(addsuffix .c,$(BOOT_NAMES))) $(GC)/core/core.c $(GC)/core/test/rdram_mirror.c $(GC)/core/pi_map.c $(GC)/native/platform.c $(GC)/native/hw.c)
$(BUILD)/host/boot/%.o: HOST_CFLAGS += -std=gnu11 -fwrapv -fno-strict-aliasing -I$(GC)/boot
# rdl_hud.c was compiled as part of the render adapter unit (HAND_CFLAGS); it keeps those semantics as a source of its own
$(BUILD)/host/render/rdl_hud.o: HOST_CFLAGS += -std=gnu11 -fwrapv -fno-strict-aliasing
$(BUILD)/host/native/%.o: HOST_CFLAGS += -std=gnu11 -fwrapv

.PHONY: all lib oracle survey prodcheck prodlink regcheck stubscan shimcheck shimoracle clean list list-oracle-link
all lib: $(LIB) $(REG_LIB)

$(LIVE_VIEW_OBJ): $(GC)/../tools/native/harness/n64_live_view.c
	@mkdir -p $(dir $@)
	$(CC) $(DEPFLAGS) $(HOST_CFLAGS) -std=gnu11 -fwrapv -c $< -o $@
$(SER_OBJ): $(GC)/../tools/native/harness/n64_ser.c
	@mkdir -p $(dir $@)
	$(CC) $(DEPFLAGS) $(HOST_CFLAGS) -std=gnu11 -fwrapv -c $< -o $@

# production = the ports + the hand-port sources + the native state + the runtime state (pp_rt.c); no registry, no shim table, no stub
PROD_HAND_OBJS := $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(HAND_SRCS))
PROD_OBJS := $(PROD_PORT_OBJS) $(BUILD)/obj/rt/pp_rt.o $(PROD_HAND_OBJS) $(NATIVE_LIB_DEPS)
# the registry (test infrastructure): dispatch by ROM address, its tables, the hand adapter lanes, the shims and the loud-stub fallback
REG_LIB  := $(BUILD)/libgamecore_registry.a
REG_OBJS := $(LIVE_VIEW_OBJ) $(SER_OBJ) $(PROD_REG_OBJ) $(BUILD)/obj/rt/pp_registry.o $(BUILD)/obj/rt/pp_shadow.o $(SHIM_OBJS) $(SHIM_FALLBACK_OBJS) $(HAND_OBJS) $(BUILD)/obj/gen_hand/hand_discovered.o
$(REG_LIB): $(REG_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	@$(AR) rcs $@ $(REG_OBJS)
# the production library defines and references no registry symbol (the runner and the apps link it without libgamecore_registry.a)
REG_SYMS := pp_call pp_call_v pp_call_i pp_call_f pp_call_d pp_call_l pp_lookup pp_lookup_generated pp_lookup_hand pp_lookup_name pp_run_port \
            pp_registry pp_registry_count pp_hand_table pp_hand_install pp_hand_add pp_hand_add_list pp_unported_call pp_ovl_dispatch \
            pp_shim_table pp_shim_lookup pp_shim_invoke pp_stub_stats pp_prefer_ports pp_use_hand pp_cur_port pp_port_reach_hook \
            pp_stub_frame_stats pp_stub_frame_mark pp_port_reset pp_cur_nargs pp_call_nargs pp_cur_entry_sp pp_registry_start \
            pp_registry_init_hook pp_hand_count pp_hand_source pp_hand_add_list_from pp_port_calls pp_unported_calls pp_ovl_resident
PRODLINK_LIB ?= $(LIB)
prodlink: $(PRODLINK_LIB)
	@nm $(PRODLINK_LIB) 2>/dev/null | awk 'NF >= 2 && $$(NF-1) ~ /^[TDSBCUtdsbc]$$/ { n = $$NF; sub(/^_/, "", n); print $$(NF-1), n }' | \
	  awk 'BEGIN { split("$(REG_SYMS)", r, " "); for (i in r) want[r[i]] = 1 } ($$2 in want) { print "registry symbol in the production library:", $$1, $$2; bad = 1 } END { exit bad }' \
	  && echo "prodlink: $(PRODLINK_LIB) defines and references none of the $(words $(REG_SYMS)) registry symbols"
$(LIB): $(PROD_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
ifeq ($(OS),Windows_NT)
	$(file >$@.rsp,$(PROD_OBJS))
	@$(AR) rcs $@ @$@.rsp
else
	@$(AR) rcs $@ $(PROD_OBJS)
endif
	@echo "built $@ ($(words $(PROD_PORT_OBJS)) port objects, $(words $(PROD_HAND_OBJS)) hand-port source objects; no registry)"

# every port source (production and wave-1 validation): obj/<tree path>.o
ALL_PORT_SRCS := $(sort $(PP_PROD_SRCS) $(PP_GEN_SRCS) $(PP_OVR_SRCS) tests/oracle/registry.c)
$(patsubst %.c,$(BUILD)/obj/%.o,$(ALL_PORT_SRCS)): $(BUILD)/obj/%.o: $(GC)/%.c $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -c $< -o $@
$(PROD_REG_OBJ): $(ROOT)/registry_prod.c $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -c $< -o $@

$(BUILD)/obj/shims/%.o: $(ROOT)/shims/%.c $(ROOT)/pp_rt.h $(ROOT)/shims/pp_shims.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -c $< -o $@
$(BUILD)/obj/harness_shims/%.o: $(HARN)/shims/%.c $(ROOT)/pp_rt.h $(ROOT)/shims/pp_shims.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -I$(HARN) -c $< -o $@

$(BUILD)/obj/rt/pp_fallback_stub_inner.o: $(ROOT)/pp_fallback_stub.c $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -Dpp_unported_call=pp_stub_unported_call -c $< -o $@

$(BUILD)/obj/rt/pp_fallback_rom_shimoracle.o: $(ROOT)/test/pp_fallback_rom.c $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -Dpp_unported_call=pp_rom_unported_call -c $< -o $@

$(BUILD)/obj/hand/hand_adapters.o: $(ROOT)/hand_adapters.c $(ROOT)/pp_rt.h $(HAND_DISC)
	@mkdir -p $(dir $@)
	$(CC) $(DEPFLAGS) $(HAND_CFLAGS) $(HAND_DEFS) -c $< -o $@
$(foreach a,$(HAND_ADAPTERS),$(eval $(BUILD)/obj/hand/$(notdir $(a:.c=.o)): $(a) $(ROOT)/pp_rt.h $(HAND_DISC)))
$(patsubst %.c,$(BUILD)/obj/hand/%.o,$(notdir $(HAND_ADAPTERS))):
	@mkdir -p $(dir $@)
	$(CC) $(DEPFLAGS) $(HAND_CFLAGS) $(HAND_DEFS) -c $(filter %_adapters.c,$^) -o $@

$(BUILD)/obj/gen_hand/hand_discovered.o: $(HAND_DISC) $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(HAND_CFLAGS) -c $< -o $@

$(BUILD)/obj/rt/%.o: $(ROOT)/%.c $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -c $< -o $@
# the validation-only pieces (the R4300 interpreter, the ROM fallback, the differential oracle) are under runtime/test
$(BUILD)/obj/rt/%.o: $(ROOT)/test/%.c $(ROOT)/pp_rt.h
	@mkdir -p $(dir $@)
	@$(CC) $(DEPFLAGS) $(PP_CFLAGS) -I$(ROOT)/test -c $< -o $@

$(BUILD)/host/%.o: $(GC)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(DEPFLAGS) $(HOST_CFLAGS) -c $< -o $@

oracle: $(BUILD)/oracle
# + the host shims (pp_shim_lookup: hand adapters that dispatch through them)
$(BUILD)/oracle: $(PORT_OBJS) $(VAL_OBJS) $(ORACLE_HOST_OBJS) $(SHIM_OBJS) $(SHIM_DEPS) $(LIB) $(GCLIB)
	@$(CC) -o $@ $(PORT_OBJS) $(VAL_OBJS) $(ORACLE_HOST_OBJS) $(SHIM_OBJS) $(SHIM_DEPS) $(LIB) $(GCLIB) -lz -lm -lpthread && echo "linked $@"
# the hand-written subsystems (the boot layer the ports name): libgamecore.a, linked after the ported library
$(GCLIB): FORCE
	@$(MAKE) -s -C $(GC) lib BUILD=$(GCB)/lib >/dev/null
FORCE:

# link inputs of the oracle (tools/port/mutgate.py relinks mutants from these)
list-oracle-link:
	@for f in $(PORT_OBJS) $(VAL_OBJS) $(ORACLE_HOST_OBJS) $(SHIM_OBJS) $(SHIM_DEPS) $(LIB) $(GCLIB); do echo "$$f"; done

survey: $(BUILD)/survey
$(BUILD)/survey: $(ROOT)/test/survey.c $(ROOT)/test/mipsi.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -o $@ $^ -lz -lm

prodcheck: $(BUILD)/prodcheck
	$(BUILD)/prodcheck
$(BUILD)/prodcheck: $(TESTS)/test/test_prod.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS)
	$(CC) $(HOST_CFLAGS) -o $@ $(TESTS)/test/test_prod.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS) -lz -lm

# the native files use gnu11 (statement expressions, anonymous unions)
$(BUILD)/host/native/%.o: HOST_CFLAGS += -std=gnu11 -fwrapv
$(BUILD)/host/boot/title_pos_calc.o: HOST_CFLAGS += -std=gnu11 -fwrapv
$(BUILD)/host/boot/viewport_setup.o: HOST_CFLAGS += -std=gnu11 -fwrapv
# registry conflict check: runtime table checks (regcheck.c)
# + call-site signatures and IPA register maps (tools/port/regcheck.py)
regcheck: $(BUILD)/regcheck
	@$(BUILD)/regcheck -selftest 2>/dev/null || exit 1
	@python3 $(GC)/../tools/port/regcheck.py --selftest || exit 1
	@$(BUILD)/regcheck $(BUILD)/dispatch.tsv > $(BUILD)/regcheck.log 2>&1; rc=$$?; cat $(BUILD)/regcheck.log; \
	  python3 $(GC)/../tools/port/regcheck.py $(BUILD)/dispatch.tsv $(ROOT)/ports.mk || rc=1; exit $$rc
$(BUILD)/regcheck: $(TESTS)/test/regcheck.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS)
	$(CC) $(HOST_CFLAGS) -o $@ $(TESTS)/test/regcheck.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS) -lz -lm

# production stub inventory: tools/port/stubs.py runs it over
# the real dumps
stubscan: $(BUILD)/stubscan
$(BUILD)/stubscan: $(TESTS)/test/stubscan.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS)
	$(CC) $(HOST_CFLAGS) -o $@ $(TESTS)/test/stubscan.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS) -lz -lm

# shims: production smoke test (no mipsi) and ROM-vs-shim oracle
shimcheck: $(BUILD)/shimcheck
	$(BUILD)/shimcheck
$(BUILD)/shimcheck: $(ROOT)/shims/test_shims_prod.c $(ROOT)/shims/pp_shims.h $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS)
	$(CC) $(HOST_CFLAGS) -o $@ $(ROOT)/shims/test_shims_prod.c $(REG_LIB) $(LIB) $(PROD_LINK_DEPS) $(SHIM_DEPS) $(NATIVE_DEPS) -lz -lm

SHIM_ORACLE_OBJS := $(BUILD)/obj/shims/shim_oracle.o $(SHIM_OBJS) $(PORT_OBJS) \
	$(BUILD)/obj/rt/mipsi.o $(BUILD)/obj/rt/pp_fallback_rom_shimoracle.o
shimoracle: $(BUILD)/shim_oracle
$(BUILD)/shim_oracle: $(SHIM_ORACLE_OBJS) $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(GC)/core/core.c $(GC)/core/test/rdram_mirror.c $(GC)/core/pi_map.c) $(SHIM_DEPS) $(LIB) $(GCLIB)
	@$(CC) -o $@ $(SHIM_ORACLE_OBJS) $(patsubst $(GC)/%.c,$(BUILD)/host/%.o,$(GC)/core/core.c $(GC)/core/test/rdram_mirror.c $(GC)/core/pi_map.c) $(SHIM_DEPS) $(LIB) $(GCLIB) -lz -lm -lpthread && echo "linked $@"

# the oracle's port units, named as their objects are (obj/<name>.o; tools/port/mutgate.py)
list:
	@for f in $(patsubst $(BUILD)/obj/%.o,%.c,$(PORT_OBJS)); do echo "$$f"; done

clean:
	rm -rf $(BUILD)

# the header dependencies of the objects built so far (DEPFLAGS)
-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
