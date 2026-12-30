# mmemu — Multi Machine Emulator
# Top-level Makefile
.PHONY: all cli gui mcp libs test test-mcp test-gdb test-monitor plugins clean man serve cppcheck coverage sdk sdk-cpp sdk-python test-runner

# Default parallel jobs for faster builds (can be overridden with make -j N)
MAKEFLAGS ?= -j 12

all: cli gui mcp test-runner plugins

VERSION_HDR = src/include/version.h
VERSION    := $(shell cat VERSION 2>/dev/null || echo 0.0.0)
GIT_HASH   := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)

CXX      ?= g++
# Lua 5.4 from pkg-config: its name (lua5.4 on Debian / Ubuntu and Alpine, lua-5.4 on some, lua on
# Fedora / Arch / macOS) and its flags; LUA_CFLAGS / LUA_LIBS on the command line override them.
LUA_PC     := $(firstword $(foreach p,lua5.4 lua-5.4 lua,$(shell pkg-config --exists $(p) 2>/dev/null && echo $(p))))
LUA_CFLAGS ?= $(if $(LUA_PC),$(shell pkg-config --cflags $(LUA_PC)),-I/usr/include/lua5.4)
LUA_LIBS   ?= $(if $(LUA_PC),$(shell pkg-config --libs $(LUA_PC)),-llua5.4)

CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -Wno-unused-parameter -O2 -fPIC -fvisibility=default -MMD -MP
INCLUDES  = -Isrc -Isrc/include -Isrc/cli/main -Isrc/gui/main -Isrc/libcore/main \
	-Isrc/libdebug/main -Isrc/libdevices/main -Isrc/libmem/main \
	-Isrc/libtoolchain/main -Isrc/mcp/main -Isrc/plugin_loader/main \
	-Isrc/plugins/6502/main -Isrc/plugins/devices/via6522/main \
	-Isrc/plugins/devices/vic6560/main -Isrc/plugins/machines/vic20/main \
	-Isrc/plugins/devices/kbd_vic20/main -Isrc/plugins/viceImporter/main \
	-Isrc/plugins/devices/c64_pla/main -Isrc/plugins/devices/cia6526/main \
	-Isrc/plugins/devices/vic2/main -Isrc/plugins/devices/sid6581/main \
	-Isrc/plugins/devices/sid_pair/main \
	-Isrc/plugins/machines/c64/main -Isrc/plugins/devices/pia6520/main \
	-Isrc/plugins/devices/crtc6545/main -Isrc/plugins/devices/pet_video/main \
	-Isrc/plugins/devices/pokey/main -Isrc/plugins/devices/datasette/main \
	-Isrc/plugins/devices/vera/main \
	-Isrc/plugins/devices/ted/main \
	-Isrc/plugins/devices/ym2151/main \
	-Isrc/third_party/ymfm \
	-Isrc/plugins/devices/keyboard/main \
	-Isrc/plugins/45gs02/main \
	-Isrc/plugins/devices/hyper_serial/main \
	-Isrc/plugins/devices/virtual_iec/main \
	-Isrc/plugins/devices/vic3/main \
	-Isrc/plugins/devices/mega65_hypervisor/main \
	-Isrc/plugins/devices/sdcard/main \
	-Isrc/plugins/devices/mega65_rtc/main \
	-Isrc/plugins/devices/mega65_io/main \
	-Isrc/plugins/devices/f018b_dma/main \
	-Isrc/plugins/devices/audio_dma/main \
	-Isrc/plugins/devices/map_mmu/main \
	-Isrc/plugins/machines/mega65/main \
	-Isrc/plugins/machines/pet/main -Itests/src \
	$(LUA_CFLAGS)

BINDIR   = bin
LIBDIR   = lib
ILIBDIR  = lib/internal
MANDIR   = man

# wxWidgets configuration
WXCXXFLAGS = $(shell wx-config --cxxflags)
WXLIBS     = $(shell wx-config --libs aui,stc,xrc,html,qa,core,xml,net,base)

# Host game controllers in the GUI (optional: SDL2's game-controller API)
SDL2_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null)
ifneq ($(SDL2_LIBS),)
SDL2_CXXFLAGS := $(shell pkg-config --cflags sdl2) -DMMEMU_HAVE_SDL2
endif

# HTTPS in the C64 Ultimate's HTTP target (optional: OpenSSL; without it
# https:// goes out as plain HTTP to port 443, as in the firmware)
OPENSSL_LIBS := $(shell pkg-config --libs openssl 2>/dev/null)
ifneq ($(OPENSSL_LIBS),)
OPENSSL_CXXFLAGS := $(shell pkg-config --cflags openssl) -DMMEMU_HAVE_OPENSSL
endif

# Plugins must NOT link spdlog/fmt themselves; they use host API function pointers.
# The host binary (BASE_LIBS) exports spdlog symbols; dlopen resolves them at load time.
# Each plugin is named by its file (soname) and finds the plugins it links
# against beside itself ($ORIGIN): a device lives in one plugin, and the
# plugins that use it link to it instead of compiling their own copy (#395)
PLUGIN_LIBS = -Wl,-soname,$(notdir $@) -Wl,-rpath,'$$ORIGIN' -L$(LIBDIR)

# libca45 (the MEGA65 compiler suite's assembler as a library, its
# include/ca45/ca45.hpp): the 45GS02 ca45 backend's assembleLine() (the CLI's
# and MCP's dot-assembly) uses it when it is found. CA45_DIR is a built
# m65compiler checkout (lib45/libca45.a) or an install prefix (lib/libca45.a);
# without it assembleLine() returns -1 and the 6502 assembler is used instead.
CA45_DIR ?= $(firstword $(wildcard ../m65compiler /usr/local))
CA45_LIB := $(firstword $(wildcard $(CA45_DIR)/lib45/libca45.a $(CA45_DIR)/lib/libca45.a))
CA45_INC := $(firstword $(wildcard $(CA45_DIR)/include/ca45/ca45.hpp))
ifneq ($(and $(CA45_LIB),$(CA45_INC)),)
CA45_CXXFLAGS = -DMMEMU_HAVE_LIBCA45 -I$(CA45_DIR)/include
CA45_LIBS     = $(CA45_LIB)
endif

# Library Sources
LIBMEM_SRCS       = src/libmem/main/ibus.cpp src/libmem/main/memory_bus.cpp \
	src/libmem/main/sparse_memory_bus.cpp src/libmem/main/libmem.cpp
LIBCORE_SRCS      = src/libcore/main/icore.cpp src/libcore/main/rom_loader.cpp src/libcore/main/core_registry.cpp \
	src/libcore/main/machines/machine_registry.cpp src/libcore/main/libcore.cpp \
	src/libcore/main/image_loader.cpp src/libcore/main/json_machine_loader.cpp \
	src/libcore/main/path_util.cpp src/libcore/main/sim_config.cpp \
	src/libcore/main/machine_speed.cpp src/libcore/main/intercept.cpp
LIBDEVICES_SRCS   = src/libdevices/main/libdevices.cpp src/libdevices/main/io_registry.cpp \
                    src/libdevices/main/ivideo_output.cpp src/libdevices/main/iaudio_inspect.cpp \
                    src/libdevices/main/device_registry.cpp src/libdevices/main/joystick.cpp \
                    src/libdevices/main/ieee488.cpp src/libdevices/main/disk_file.cpp
LIBPROJECT_SRCS   = src/libproject/main/project.cpp src/libproject/main/make_runner.cpp \
	src/libproject/main/diagnostics.cpp src/libproject/main/launcher.cpp \
	src/libproject/main/templates.cpp
LIBTOOLCHAIN_SRCS = src/libtoolchain/main/symbol_table.cpp src/libtoolchain/main/variable_symbol.cpp \
	src/libtoolchain/main/source_map.cpp src/libtoolchain/main/toolchain_registry.cpp \
	src/libtoolchain/main/debug_metadata.cpp src/libtoolchain/main/libtoolchain.cpp \
	src/libtoolchain/main/basic_tokenizer.cpp src/libtoolchain/main/gfx_decode.cpp
LIBDEBUG_SRCS     = src/libdebug/main/breakpoint_list.cpp src/libdebug/main/debug_context.cpp \
	src/libdebug/main/source_stepper.cpp src/libdebug/main/gfx_view.cpp src/libdebug/main/audio_scope.cpp src/libdebug/main/gif_writer.cpp src/libdebug/main/sid_file.cpp \
	src/libdebug/main/trace_buffer.cpp src/libdebug/main/execution_history.cpp src/libdebug/main/libdebug.cpp \
	src/libdebug/main/expression_evaluator.cpp src/libdebug/main/debug_helpers.cpp \
	src/libdebug/main/source_location_formatter.cpp src/libdebug/main/frame_analyzer.cpp \
	src/libdebug/main/stack_trace.cpp \
	src/libdebug/main/observer_registry.cpp src/libdebug/main/o45_symbol_parser.cpp \
	src/libdebug/main/o45_object_loader.cpp src/libdebug/main/lua_event_registry.cpp \
	src/libdebug/main/test_persistence.cpp src/libdebug/main/test_runner_integration.cpp \
	src/libdebug/main/test_performance_tracker.cpp
LIBPLUGINS_SRCS   = src/plugin_loader/main/plugin_loader.cpp src/plugin_loader/main/logging.cpp

# Plugin Sources
PLUGIN_CBMHLE_SRCS = src/plugins/cbm-hle/main/kernal_hle.cpp \
	src/plugins/cbm-hle/main/plugin_init.cpp

PLUGIN_6502_SRCS = src/plugins/6502/main/cpu6502.cpp \
	src/plugins/6502/main/cpu6502_cmos.cpp \
	src/plugins/6502/main/cpu6510.cpp \
	src/plugins/6502/main/disassembler_6502.cpp \
	src/plugins/6502/main/assembler_6502.cpp \
	src/plugins/6502/main/kickassembler.cpp \
	src/plugins/6502/main/plugin_init.cpp

PLUGIN_A2600_SRCS = src/plugins/machines/atari2600/main/machine_a2600.cpp \
	src/plugins/devices/tia/main/tia.cpp \
	src/plugins/devices/tia/main/tia_objects.cpp \
	src/plugins/devices/tia/main/tia_palette.cpp \
	src/plugins/devices/riot6532/main/riot6532.cpp \
	src/plugins/machines/atari2600/main/plugin_init.cpp

PLUGIN_SNES_SRCS = src/plugins/machines/snes/main/machine_snes.cpp \
	src/plugins/machines/snes/main/snes_ppu.cpp \
	src/plugins/machines/snes/main/snes_apu.cpp \
	src/plugins/machines/snes/main/snes_dsp.cpp \
	src/plugins/machines/snes/main/snes_necdsp.cpp \
	src/plugins/machines/snes/main/snes_gsu.cpp \
	src/plugins/machines/snes/main/snes_sa1.cpp \
	src/plugins/machines/snes/main/snes_cx4.cpp \
	src/plugins/machines/snes/main/snes_cx4_rom.cpp \
	src/plugins/machines/snes/main/snes_sdd1.cpp \
	src/plugins/machines/snes/main/snes_sdd1_decomp.cpp \
	src/plugins/machines/snes/main/snes_spc7110.cpp \
	src/plugins/machines/snes/main/snes_obc1.cpp \
	src/plugins/machines/snes/main/snes_st018.cpp \
	src/plugins/machines/snes/main/snes_bsx.cpp \
	src/plugins/machines/snes/main/snes_msu1.cpp \
	src/plugins/machines/snes/main/snes_sgb.cpp \
	src/plugins/machines/snes/main/spc700.cpp \
	src/plugins/machines/snes/main/plugin_init.cpp

PLUGIN_GAMEBOY_SRCS = src/plugins/machines/gameboy/main/machine_gameboy.cpp \
	src/plugins/machines/gameboy/main/sm83_core.cpp \
	src/plugins/machines/gameboy/main/sm83_disasm.cpp \
	src/plugins/machines/gameboy/main/sm83_asm.cpp \
	src/plugins/machines/gameboy/main/gameboy.cpp \
	src/plugins/machines/gameboy/main/gb_cpu.cpp \
	src/plugins/machines/gameboy/main/gb_ppu.cpp \
	src/plugins/machines/gameboy/main/gb_apu.cpp \
	src/plugins/machines/gameboy/main/gb_cart.cpp \
	src/plugins/machines/gameboy/main/plugin_init.cpp

PLUGIN_NES_SRCS = src/plugins/machines/nes/main/machine_nes.cpp \
	src/plugins/machines/nes/main/nes_cpu.cpp \
	src/plugins/machines/nes/main/nes_ppu.cpp \
	src/plugins/machines/nes/main/nes_apu.cpp \
	src/plugins/machines/nes/main/nes_cart.cpp \
	src/plugins/machines/nes/main/plugin_init.cpp

PLUGIN_APPLE2_SRCS = src/plugins/machines/apple2/main/machine_apple2.cpp \
	src/plugins/machines/apple2/main/machine_apple2gs.cpp \
	src/plugins/machines/apple2/main/gs_drive35.cpp \
	src/plugins/machines/apple2/main/gs_smartport.cpp \
	src/plugins/machines/apple2/main/gs_doc.cpp \
	src/plugins/machines/apple2/main/gs_scc.cpp \
	src/plugins/machines/apple2/main/smartport_bus.cpp \
	src/plugins/machines/apple2/main/mockingboard.cpp \
	src/plugins/machines/apple2/main/super_serial.cpp \
	src/plugins/machines/apple2/main/mouse_card.cpp \
	src/plugins/machines/apple2/main/disk2.cpp \
	src/plugins/devices/apple2_video/main/apple2_video.cpp \
	src/plugins/machines/apple2/main/plugin_init.cpp

PLUGIN_SPECTRUM_SRCS = src/plugins/machines/spectrum/main/machine_spectrum.cpp \
	src/plugins/machines/spectrum/main/spectrum_tape.cpp \
	src/plugins/machines/spectrum/main/spi_sd_card.cpp \
	src/plugins/machines/spectrum/main/plugin_init.cpp
PLUGIN_COCO_SRCS = src/plugins/machines/coco/main/machine_coco.cpp \
	src/plugins/machines/coco/main/coco_cart.cpp \
	src/plugins/machines/coco/main/coco_storage.cpp \
	src/plugins/machines/coco/main/coco_addons.cpp \
	src/plugins/devices/tms7000/main/tms7000.cpp \
	src/plugins/devices/sp0256/main/sp0256.cpp \
	src/plugins/devices/coco_sdc/main/coco_sdc.cpp \
	src/plugins/devices/xt_hdc/main/xt_hdc.cpp \
	src/plugins/devices/drivewire/main/drivewire_server.cpp \
	src/plugins/machines/coco/main/machine_dragon.cpp \
	src/plugins/machines/coco/main/dragon_dos.cpp \
	src/plugins/machines/coco/main/coco_paks.cpp \
	src/plugins/machines/coco/main/dragon_pro.cpp \
	src/plugins/machines/coco/main/machine_coco3.cpp \
	src/plugins/devices/gime/main/gime.cpp \
	src/plugins/devices/gime/main/gime_font.cpp \
	src/plugins/devices/mc6883/main/mc6883.cpp \
	src/plugins/devices/mc6821/main/mc6821.cpp \
	src/plugins/machines/coco/main/plugin_init.cpp
PLUGIN_TRS80_SRCS = src/plugins/machines/trs80/main/machine_trs80.cpp \
	src/plugins/machines/trs80/main/trs80_system.cpp \
	src/plugins/machines/trs80/main/trs80_font.cpp \
	src/plugins/machines/trs80/main/trs80_tape.cpp \
	src/plugins/machines/trs80/main/trs80_serial.cpp \
	src/plugins/machines/trs80/main/trs80_hard.cpp \
	src/plugins/machines/trs80/main/trs80_stringy.cpp \
	src/plugins/machines/trs80/main/plugin_init.cpp
PLUGIN_BBC_SRCS = src/plugins/machines/bbc/main/machine_bbc.cpp \
	src/plugins/machines/bbc/main/bbc_via.cpp \
	src/plugins/machines/bbc/main/bbc_disc.cpp \
	src/plugins/machines/bbc/main/bbc_tape.cpp \
	src/plugins/machines/bbc/main/bbc_tube.cpp \
	src/plugins/machines/bbc/main/machine_electron.cpp \
	src/plugins/devices/bbc_video/main/bbc_video.cpp \
	src/plugins/machines/bbc/main/plugin_init.cpp

PLUGIN_65816_SRCS = src/plugins/65816/main/cpu65816.cpp \
	src/plugins/65816/main/plugin_init.cpp
PLUGIN_ARM_SRCS = src/plugins/arm/main/cpu_arm2.cpp \
	src/plugins/arm/main/plugin_init.cpp
PLUGIN_6809_SRCS = src/plugins/6809/main/cpu6809.cpp \
	src/plugins/6809/main/cpu6309.cpp \
	src/plugins/6809/main/plugin_init.cpp
PLUGIN_6801_SRCS = src/plugins/6801/main/cpu6801.cpp \
	src/plugins/6801/main/asm6801.cpp \
	src/plugins/6801/main/plugin_init.cpp
PLUGIN_MC10_SRCS = src/plugins/machines/mc10/main/machine_mc10.cpp \
	src/plugins/machines/mc10/main/mc10_cart.cpp \
	src/plugins/devices/ef9345/main/ef9345.cpp \
	src/plugins/machines/mc10/main/plugin_init.cpp
PLUGIN_8085_SRCS = src/plugins/8085/main/cpu8085.cpp \
	src/plugins/8085/main/opcodes8085.cpp \
	src/plugins/8085/main/asm8085.cpp \
	src/plugins/8085/main/plugin_init.cpp
PLUGIN_M100_SRCS = src/plugins/machines/m100/main/machine_m100.cpp \
	src/plugins/machines/m100/main/m100_system.cpp \
	src/plugins/machines/m100/main/pc8201.cpp \
	src/plugins/machines/m100/main/kyocera_keys.cpp \
	src/plugins/devices/hd44102/main/hd44102.cpp \
	src/plugins/devices/hd44102/main/m100_lcd.cpp \
	src/plugins/devices/hd61830/main/hd61830.cpp \
	src/plugins/devices/hd61830/main/hd61830_font.cpp \
	src/plugins/devices/i8155/main/i8155.cpp \
	src/plugins/devices/i8251/main/i8251.cpp \
	src/plugins/devices/im6402/main/im6402.cpp \
	src/plugins/devices/upd1990a/main/upd1990a.cpp \
	src/plugins/devices/rp5c01/main/rp5c01.cpp \
	src/plugins/devices/tpdd/main/tpdd.cpp \
	src/plugins/devices/mc14412/main/mc14412.cpp \
	src/plugins/devices/barcode/main/barcode_wand.cpp \
	src/plugins/devices/rampac/main/rampac.cpp \
	src/plugins/devices/rex/main/rex.cpp \
	src/plugins/devices/rex/main/rexcpm.cpp \
	src/plugins/devices/dvi/main/dvi.cpp \
	src/plugins/machines/m100/main/plugin_init.cpp
PLUGIN_Z80_SRCS = src/plugins/z80/main/cpu_z80.cpp \
	src/plugins/z80/main/disasm_z80.cpp \
	src/plugins/z80/main/plugin_init.cpp

PLUGIN_45GS02_SRCS = src/plugins/45gs02/main/cpu45gs02.cpp \
	src/plugins/45gs02/main/ca45_assembler.cpp \
	src/plugins/45gs02/main/plugin_init.cpp

PLUGIN_HYPERSERIAL_SRCS = src/plugins/devices/hyper_serial/main/hyper_serial.cpp \
	src/plugins/devices/hyper_serial/main/plugin_init.cpp

PLUGIN_VIA6522_SRCS = src/plugins/devices/via6522/main/via6522.cpp \
	src/plugins/devices/via6522/main/plugin_init.cpp

PLUGIN_VIC6560_SRCS = src/plugins/devices/vic6560/main/vic6560.cpp \
	src/plugins/devices/vic6560/main/plugin_init.cpp

PLUGIN_KBDVIC20_SRCS = src/plugins/devices/kbd_vic20/main/kbd_vic20.cpp \
	src/plugins/devices/kbd_vic20/main/plugin_init.cpp

# Machine plugins: Split into Core vs GUI parts
PLUGIN_VIC20_CORE_SRCS =
PLUGIN_VIC20_GUI_SRCS  = src/plugins/machines/vic20/main/plugin_init.cpp

PLUGIN_C64_CORE_SRCS = src/plugins/machines/c64/main/kbd_c64.cpp
PLUGIN_C64_GUI_SRCS  = src/plugins/machines/c64/main/plugin_init.cpp

PLUGIN_VICEIMPORTER_SRCS = src/plugins/viceImporter/main/plugin_main.cpp \
	src/plugins/viceImporter/main/rom_discovery.cpp \
	src/plugins/viceImporter/main/rom_importer.cpp \
	src/plugins/viceImporter/main/rom_import_pane.cpp

PLUGIN_MEGA65IMPORTER_SRCS = src/plugins/mega65Importer/main/plugin_main.cpp \
	src/plugins/mega65Importer/main/rom_discovery.cpp \
	src/plugins/mega65Importer/main/rom_importer.cpp \
	src/plugins/mega65Importer/main/rom_import_pane.cpp

PLUGIN_C64PLA_SRCS = src/plugins/devices/c64_pla/main/c64_pla.cpp \
	src/plugins/devices/c64_pla/main/plugin_init.cpp

PLUGIN_REU_SRCS = src/plugins/devices/reu/main/reu.cpp \
	src/plugins/devices/reu/main/plugin_init.cpp

PLUGIN_GEORAM_SRCS = src/plugins/devices/georam/main/georam.cpp \
	src/plugins/devices/georam/main/plugin_init.cpp
PLUGIN_U64_TURBO_SRCS = src/plugins/devices/u64_turbo/main/u64_turbo.cpp \
	src/plugins/devices/u64_turbo/main/plugin_init.cpp
PLUGIN_U64_SIDS_SRCS = src/plugins/devices/u64_sids/main/u64_sids.cpp \
	src/plugins/devices/u64_sids/main/plugin_init.cpp
PLUGIN_U64_CMDIF_SRCS = src/plugins/devices/u64_cmdif/main/u64_cmdif.cpp \
	src/plugins/devices/u64_cmdif/main/ultimate_dos.cpp \
	src/plugins/devices/u64_cmdif/main/cbm_image_dir.cpp \
	src/plugins/devices/u64_cmdif/main/network_target.cpp \
	src/plugins/devices/u64_cmdif/main/softiec_target.cpp \
	src/plugins/devices/u64_cmdif/main/http_target.cpp \
	src/plugins/devices/u64_cmdif/main/plugin_init.cpp

PLUGIN_MOUSE1351_SRCS = src/plugins/devices/mouse1351/main/plugin_init.cpp
PLUGIN_PADDLES_SRCS = src/plugins/devices/paddles/main/plugin_init.cpp

PLUGIN_ACIA6551_SRCS = src/plugins/devices/acia6551/main/acia6551.cpp \
	src/plugins/devices/acia6551/main/hayes_modem.cpp \
	src/plugins/devices/acia6551/main/plugin_init.cpp

PLUGIN_WD17XX_SRCS = src/plugins/devices/wd17xx/main/wd17xx.cpp \
	src/plugins/devices/wd17xx/main/floppy_disk.cpp \
	src/plugins/devices/wd17xx/main/plugin_init.cpp

PLUGIN_CIA6526_SRCS = src/plugins/devices/cia6526/main/cia6526.cpp \
	src/plugins/devices/cia6526/main/plugin_init.cpp

PLUGIN_VIC2_SRCS = src/plugins/devices/vic2/main/vic2.cpp \
	src/plugins/devices/vic2/main/plugin_init.cpp

PLUGIN_VIC3_SRCS = src/plugins/devices/vic3/main/vic3.cpp \
	src/plugins/devices/vic3/main/plugin_init.cpp

PLUGIN_VIC4_SRCS = src/plugins/devices/vic4/main/vic4.cpp \
	src/plugins/devices/vic4/main/plugin_init.cpp

PLUGIN_SID6581_SRCS = src/plugins/devices/sid6581/main/sid6581.cpp \
	src/plugins/devices/sid6581/main/combined_waveforms.cpp \
	src/plugins/devices/sid6581/main/sid_voice.cpp \
	src/plugins/devices/sid6581/main/spectral_analyzer.cpp \
	src/plugins/devices/sid6581/main/plugin_init.cpp

PLUGIN_PIA6520_SRCS = src/plugins/devices/pia6520/main/pia6520.cpp \
	src/plugins/devices/pia6520/main/plugin_init.cpp

PLUGIN_PLUS4_SRCS = src/plugins/machines/plus4/main/machine_plus4.cpp \
	src/plugins/machines/plus4/main/plugin_init.cpp

PLUGIN_C128_SRCS = src/plugins/machines/c128/main/machine_c128.cpp \
                   src/plugins/machines/c128/main/c128_carts.cpp \
	src/plugins/devices/vdc8563/main/vdc8563.cpp \
	src/plugins/machines/c128/main/plugin_init.cpp

PLUGIN_IEEE488_SRCS = src/plugins/devices/ieee488/main/ieee488_bus.cpp \
	src/plugins/devices/ieee488/main/cbm_host_dos.cpp \
	src/plugins/devices/ieee488/main/cbm_image_dos.cpp \
	src/plugins/devices/ieee488/main/imd_disk.cpp \
	src/plugins/devices/ieee488/main/plugin_init.cpp

PLUGIN_CBMLOADER_SRCS = src/plugins/cbm-loader/main/prg_loader.cpp \
	src/plugins/cbm-loader/main/crt_parser.cpp \
	src/plugins/cbm-loader/main/cbm_cart_handler.cpp \
	src/plugins/cbm-loader/main/c64_cart.cpp \
	src/plugins/cbm-loader/main/cbm_sector_disk.cpp \
	src/plugins/cbm-loader/main/d64_parser.cpp \
	src/plugins/cbm-loader/main/g64_parser.cpp \
	src/plugins/cbm-loader/main/t64_parser.cpp \
	src/plugins/cbm-loader/main/disk_loader.cpp \
	src/plugins/cbm-loader/main/plugin_init.cpp

PLUGIN_CRTC6545_SRCS = src/plugins/devices/crtc6545/main/crtc6545.cpp \
	src/plugins/devices/crtc6545/main/plugin_init.cpp

PLUGIN_PETVIDEO_SRCS = src/plugins/devices/pet_video/main/pet_video.cpp \
	src/plugins/devices/pet_video/main/plugin_init.cpp

PLUGIN_PET_SRCS = src/plugins/machines/pet/main/plugin_init.cpp \
	src/plugins/devices/keyboard/main/keyboard_matrix_pet.cpp

PLUGIN_ANTIC_SRCS = src/plugins/devices/antic/main/antic.cpp \
	src/plugins/devices/antic/main/plugin_init.cpp

PLUGIN_SPECTRUM_AY_SRCS = src/plugins/devices/spectrum_ay/main/spectrum_ay.cpp \
	src/plugins/devices/spectrum_ay/main/plugin_init.cpp

PLUGIN_SN76489_SRCS = src/plugins/devices/sn76489/main/sn76489.cpp \
	src/plugins/devices/sn76489/main/plugin_init.cpp

PLUGIN_COCO_TAPE_SRCS = src/plugins/devices/coco_tape/main/coco_tape.cpp \
	src/plugins/devices/coco_tape/main/plugin_init.cpp

PLUGIN_MC6847_SRCS = src/plugins/devices/mc6847/main/mc6847.cpp \
	src/plugins/devices/mc6847/main/mc6847_font.cpp \
	src/plugins/devices/mc6847/main/plugin_init.cpp

PLUGIN_SERIAL_ENDPOINT_SRCS = src/plugins/devices/serial_endpoint/main/serial_endpoint.cpp \
	src/plugins/devices/serial_endpoint/main/plugin_init.cpp

PLUGIN_GTIA_SRCS = src/plugins/devices/gtia/main/gtia.cpp \
	src/plugins/devices/gtia/main/plugin_init.cpp

PLUGIN_DATASETTE_SRCS = src/plugins/devices/datasette/main/datasette.cpp \
        src/plugins/devices/datasette/main/plugin_init.cpp

PLUGIN_POKEY_SRCS = src/plugins/devices/pokey/main/pokey.cpp \
	src/plugins/devices/pokey/main/plugin_init.cpp

PLUGIN_VERA_SRCS = src/plugins/devices/vera/main/vera.cpp \
	src/plugins/devices/vera/main/sdcard_spi.cpp \
	src/plugins/devices/vera/main/vera_psg.cpp \
	src/plugins/devices/vera/main/vera_pcm.cpp \
	src/plugins/devices/vera/main/plugin_init.cpp

PLUGIN_TED_SRCS = src/plugins/devices/ted/main/ted.cpp \
	src/plugins/devices/ted/main/ted_video.cpp \
	src/plugins/devices/ted/main/ted_sound.cpp \
	src/plugins/devices/ted/main/plugin_init.cpp

PLUGIN_DRIVE1541_SRCS = src/plugins/devices/drive1541/main/drive1541.cpp \
	src/plugins/devices/drive1541/main/gcr.cpp \
	src/plugins/devices/drive1541/main/p64.cpp \
	src/plugins/devices/drive1541/main/plugin_init.cpp

PLUGIN_VIRTUALIEC_SRCS = src/plugins/devices/virtual_iec/main/virtual_iec.cpp \
	src/plugins/devices/virtual_iec/main/plugin_init.cpp \
	src/plugins/devices/iec_drive/main/iec_drive.cpp

PLUGIN_F018B_DMA_SRCS = src/plugins/devices/f018b_dma/main/f018b_dma.cpp \
	src/plugins/devices/f018b_dma/main/plugin_init.cpp

PLUGIN_AUDIODMA_SRCS = src/plugins/devices/audio_dma/main/audio_dma.cpp \
	src/plugins/devices/audio_dma/main/plugin_init.cpp

PLUGIN_OPL2_SRCS = src/plugins/devices/opl2/main/opl2.cpp \
	src/plugins/devices/opl2/main/plugin_init.cpp

PLUGIN_MAP_MMU_SRCS = src/plugins/devices/map_mmu/main/map_mmu.cpp \
	src/plugins/devices/map_mmu/main/key_register.cpp \
	src/plugins/devices/map_mmu/main/c64_bank_controller.cpp \
	src/plugins/devices/map_mmu/main/plugin_init.cpp

PLUGIN_SID_PAIR_SRCS = src/plugins/devices/sid_pair/main/sid_pair.cpp \
	src/plugins/devices/sid_pair/main/plugin_init.cpp

PLUGIN_ATARI_SRCS = src/plugins/machines/atari/main/machine_atari.cpp \
	src/plugins/machines/atari/main/plugin_init.cpp \
	src/plugins/machines/atari/main/atari_sio.cpp \
	src/plugins/machines/atari/main/atari_cart.cpp

PLUGIN_X16_SRCS = src/plugins/machines/x16/main/machine_x16.cpp \
	src/plugins/devices/ym2151/main/ym2151.cpp \
	src/third_party/ymfm/ymfm_opm.cpp \
	src/plugins/machines/x16/main/x16_i2c.cpp \
	src/plugins/machines/x16/main/x16_hostfs.cpp \
	src/plugins/machines/x16/main/plugin_init.cpp

PLUGIN_MEGA65_SRCS = src/plugins/machines/mega65/main/machine_mega65.cpp \
	src/plugins/devices/keyboard/main/keyboard_matrix_mega65.cpp \
	src/plugins/devices/keyboard/main/mega65_ps2_keys.cpp \
	src/plugins/devices/mega65_hypervisor/main/hypervisor_regs.cpp \
	src/plugins/devices/mega65_hypervisor/main/hdos_handler.cpp \
	src/plugins/devices/sdcard/main/sdcard.cpp \
	src/plugins/devices/sdcard/main/f011.cpp \
	src/plugins/devices/mega65_rtc/main/mega65_rtc.cpp \
	src/plugins/devices/mega65_io/main/mega65_io_stub.cpp \
	src/plugins/devices/mega65_io/main/mega65_key_tables.cpp \
	src/plugins/devices/buffered_uart/main/buffered_uart.cpp \
	src/plugins/devices/mega65_audio_mixer/main/audio_mixer.cpp \
	src/plugins/devices/mega65_vdc/main/vdc_sim.cpp \
	src/plugins/machines/mega65/main/mega65_mouse_input.cpp \
	src/plugins/devices/mega65_ethernet/main/mega65_ethernet.cpp \
	src/plugins/devices/mega65_ethernet/main/user_net.cpp \
	src/plugins/machines/mega65/main/plugin_init.cpp

PLUGIN_EXIT_TRAP_SRCS = src/plugins/devices/exit_trap/main/exit_trap.cpp \
	src/plugins/devices/exit_trap/main/plugin_init.cpp

PLUGIN_MEGA65_MATH_SRCS = src/plugins/devices/mega65_math/main/mega65_math.cpp \
	src/plugins/devices/mega65_math/main/plugin_init.cpp

GUI_SRCS = src/gui/main/main.cpp \
	src/gui/main/dock_layout.cpp \
	src/gui/main/source_pane.cpp \
	src/gui/main/graphics_pane.cpp \
	src/gui/main/sid_scope_pane.cpp \
	src/gui/main/machine_selector.cpp \
	src/gui/main/register_pane.cpp \
	src/gui/main/memory_pane.cpp \
	src/gui/main/disasm_pane.cpp \
	src/gui/main/console_pane.cpp \
	src/gui/main/cartridge_pane.cpp \
	src/gui/main/breakpoint_pane.cpp \
	src/gui/main/symbol_pane.cpp \
	src/gui/main/stack_pane.cpp \
	src/gui/main/machine_inspector_pane.cpp \
	src/gui/main/device_info_pane.cpp \
	src/gui/main/register_watch_pane.cpp \
	src/gui/main/trace_pane.cpp \
	src/gui/main/screen_pane.cpp \
        src/gui/main/tape_pane.cpp \
        src/gui/main/drive_status_pane.cpp \
	src/gui/main/mega65_status_pane.cpp \
	src/gui/main/dialogs/assemble_dialog.cpp \
	src/gui/main/dialogs/calculator_dialog.cpp \
	src/gui/main/dialogs/tool_runner_dialog.cpp \
	src/cli/main/cli_interpreter.cpp \
	src/gui/main/plugin_pane_manager.cpp \
	src/cli/main/plugin_command_registry.cpp \
	src/gui/main/gui_utils.cpp \
	src/gui/main/audio_output.cpp \
	src/gui/main/host_gamepad.cpp

CLI_SRCS = src/cli/main/main.cpp \
	src/cli/main/cli_interpreter.cpp \
	src/cli/main/gdb_server.cpp \
	src/cli/main/serial_monitor_server.cpp \
	src/cli/main/vice_monitor_protocol.cpp \
	src/cli/main/vice_monitor_server.cpp \
	src/cli/main/vice_snapshot.cpp \
	src/cli/main/lua_engine.cpp \
	src/cli/main/plugin_command_registry.cpp \
	src/cli/main/hardware_test_bridge.cpp \
	src/cli/main/cross_validation_runner.cpp \
	src/cli/main/unified_test_runner.cpp \
	src/cli/main/validate_cmd.cpp \
	src/cli/main/xemu_bridge.cpp \
	src/cli/main/sid_test_programs.cpp \
	src/plugins/devices/sid6581/main/spectral_analyzer.cpp \
	src/plugins/devices/sid6581/main/sid_validation_suite.cpp

MCP_SRCS = src/mcp/main/main.cpp src/plugins/devices/datasette/main/datasette.cpp src/plugins/cbm-loader/main/tap_parser.cpp \
	src/mcp/main/plugin_tool_registry.cpp

# Test Sources
TEST_SRCS = tests/src/test_main.cpp \
	src/plugins/devices/acia6551/test/test_acia6551.cpp \
	src/plugins/devices/acia6551/test/test_hayes_modem.cpp \
	src/plugins/devices/wd17xx/test/test_wd17xx.cpp \
	src/plugins/devices/coco_sdc/test/test_coco_sdc.cpp \
	src/plugins/devices/tms7000/test/test_tms7000.cpp \
	src/plugins/devices/sp0256/test/test_sp0256.cpp \
	src/plugins/devices/xt_hdc/test/test_xt_hdc.cpp \
	src/plugins/devices/drivewire/test/test_drivewire_server.cpp \
	src/plugins/devices/wd17xx/test/test_floppy_images.cpp \
	tests/src/test_c64_tape.cpp \
	tests/src/test_tape_roundtrip.cpp \
	src/cli/test/test_cli.cpp \
	src/gui/test/test_gui_logic.cpp \
	src/gui/test/test_host_gamepad.cpp \
	src/libmem/test/test_flatmembus.cpp \
	src/libmem/test/test_sparse_memory_bus.cpp \
	src/libcore/test/test_libcore.cpp \
	src/libcore/test/test_registry.cpp \
	src/libcore/test/test_machine_speed.cpp \
	src/libcore/test/test_intercept.cpp \
	src/libcore/test/test_json_machine_loader.cpp \
	src/libcore/test/test_machine_boot.cpp \
	src/libdevices/test/test_devices.cpp \
	src/libdevices/test/test_ieee488.cpp \
	src/libdevices/test/test_disk_file.cpp \
	src/libdevices/test/test_io_peek.cpp \
	src/libdevices/test/test_lazy_ticks.cpp \
	src/libdebug/test/test_debug.cpp \
	src/libdebug/test/test_trace_buffer.cpp src/libdebug/test/test_execution_history.cpp \
	src/libdebug/test/test_gif_writer.cpp \
	src/libdebug/test/test_sid_file.cpp \
	src/libdebug/test/test_expression_evaluator.cpp \
	src/libdebug/test/test_persistence.cpp \
	src/libtoolchain/test/test_toolchain.cpp \
	src/libtoolchain/test/test_symbol_table_enhanced.cpp \
	src/libtoolchain/test/test_debug_metadata.cpp \
	src/libcore/test/test_machine_symbols.cpp \
	src/plugins/6502/test/test_cpu6502.cpp \
	src/plugins/6502/test/test_cpu_opcode_suites.cpp \
	src/plugins/machines/x16/test/test_x16_i2c.cpp \
	src/plugins/machines/x16/test/test_x16_machine.cpp \
	src/plugins/machines/x16/test/test_x16_hostfs.cpp \
	src/plugins/devices/ieee488/test/test_ieee488_bus.cpp \
	src/plugins/devices/ieee488/test/test_cbm_image_dos.cpp \
	src/plugins/devices/keyboard/test/test_keyboard_matrix_pet.cpp \
	src/plugins/devices/keyboard/test/test_mega65_ps2_keys.cpp \
	src/plugins/machines/plus4/test/test_plus4_machine.cpp \
	src/plugins/machines/c128/test/test_c128_machine.cpp \
	src/plugins/z80/test/test_z80.cpp \
	src/plugins/8085/test/test_cpu8085.cpp \
	src/plugins/z80/test/test_z80_fuse.cpp \
	src/plugins/6809/test/test_cpu6809.cpp \
	src/plugins/6809/test/test_cpu6309.cpp \
	src/plugins/arm/test/test_cpu_arm2.cpp \
	src/plugins/65816/test/test_cpu65816.cpp \
	src/plugins/devices/riot6532/test/test_riot6532.cpp \
	src/plugins/devices/tia/test/test_tia.cpp \
	src/plugins/machines/atari2600/test/test_a2600_machine.cpp \
	src/plugins/machines/nes/test/test_nes_machine.cpp \
	src/plugins/machines/nes/test/test_nes_roms.cpp \
	src/plugins/machines/snes/test/test_spc700.cpp \
	src/plugins/machines/snes/test/test_snes_machine.cpp \
	src/plugins/machines/snes/test/test_snes_roms.cpp \
	src/plugins/machines/snes/test/test_snes_necdsp.cpp \
	src/plugins/machines/snes/test/test_snes_gsu.cpp \
	src/plugins/machines/snes/test/test_snes_sa1.cpp \
	src/plugins/machines/snes/test/test_snes_cx4.cpp \
	src/plugins/machines/snes/test/test_snes_sdd1.cpp \
	src/plugins/machines/snes/test/test_snes_spc7110.cpp \
	src/plugins/machines/snes/test/test_snes_obc1.cpp \
	src/plugins/machines/snes/test/test_snes_apu.cpp \
	src/plugins/machines/snes/test/test_snes_input.cpp \
	src/plugins/machines/snes/test/test_snes_sufami.cpp \
	src/plugins/machines/snes/test/test_snes_bsx.cpp \
	src/plugins/machines/snes/test/test_snes_msu1.cpp \
	src/plugins/machines/snes/test/test_snes_st018.cpp \
	src/plugins/machines/snes/test/test_snes_sgb.cpp \
	src/plugins/machines/gameboy/test/test_gameboy.cpp \
	src/plugins/machines/gameboy/test/test_gameboy_roms.cpp \
	src/plugins/machines/gameboy/test/test_gameboy_machine.cpp \
	src/plugins/machines/gameboy/test/test_sm83_disasm.cpp \
	src/plugins/machines/gameboy/test/test_sm83_asm.cpp \
	src/plugins/machines/apple2/test/test_apple2_machine.cpp \
	src/plugins/machines/apple2/test/test_apple2_disk.cpp \
	src/plugins/devices/apple2_video/test/test_apple2_video.cpp \
	src/plugins/machines/bbc/test/test_bbc_machine.cpp \
	src/plugins/machines/bbc/test/test_bbc_disc.cpp \
	src/plugins/machines/bbc/test/test_bbc_tape.cpp \
	src/plugins/machines/bbc/test/test_electron.cpp \
	src/plugins/machines/spectrum/test/test_spectrum.cpp \
	src/plugins/machines/spectrum/test/test_spectrum_tape.cpp \
	src/plugins/devices/mc6847/test/test_mc6847.cpp \
	src/plugins/devices/mc6883/test/test_mc6883.cpp \
	src/plugins/devices/mc6821/test/test_mc6821.cpp \
	src/plugins/devices/serial_endpoint/test/test_serial_endpoint.cpp \
	src/plugins/devices/hd44102/test/test_hd44102.cpp \
	src/plugins/devices/hd61830/test/test_hd61830.cpp \
	src/plugins/devices/i8155/test/test_i8155.cpp \
	src/plugins/devices/i8251/test/test_i8251.cpp \
	src/plugins/machines/m100/test/test_m100_machine.cpp \
	src/plugins/machines/m100/test/test_kyocera_siblings.cpp \
	src/plugins/machines/m100/test/test_m100_verify.cpp \
	src/plugins/devices/im6402/test/test_im6402.cpp \
	src/plugins/devices/upd1990a/test/test_upd1990a.cpp \
	src/plugins/devices/rp5c01/test/test_rp5c01.cpp \
	src/plugins/devices/tpdd/test/test_tpdd.cpp \
	src/plugins/devices/mc14412/test/test_mc14412.cpp \
	src/plugins/devices/barcode/test/test_barcode_wand.cpp \
	src/plugins/devices/rampac/test/test_rampac.cpp \
	src/plugins/devices/rex/test/test_rex.cpp \
	src/plugins/devices/dvi/test/test_dvi.cpp \
	src/plugins/machines/m100/test/test_m100_addons.cpp \
	src/plugins/machines/m100/test/test_m100_rexcpm.cpp \
	src/plugins/machines/m100/test/test_m100_rampac_real.cpp \
	src/plugins/machines/coco/test/test_coco_machine.cpp \
	src/plugins/machines/coco/test/test_coco_tape.cpp \
	src/plugins/6801/test/test_cpu6801.cpp \
	src/plugins/6801/test/test_asm6801.cpp \
	src/plugins/machines/mc10/test/test_mc10_machine.cpp \
	src/plugins/machines/mc10/test/test_mc10_roms.cpp \
	src/plugins/devices/ef9345/test/test_ef9345.cpp \
	src/plugins/machines/coco/test/test_dragon_machine.cpp \
	src/plugins/machines/coco/test/test_coco3_machine.cpp \
	src/plugins/machines/coco/test/test_coco_storage.cpp \
	src/plugins/machines/coco/test/test_coco_addons.cpp \
	src/plugins/machines/coco/test/test_coco_paks.cpp \
	src/plugins/machines/coco/test/test_coco_real_roms.cpp \
	src/plugins/devices/gime/test/test_gime.cpp \
	src/plugins/machines/trs80/test/test_trs80_machine.cpp \
	src/plugins/machines/trs80/test/test_trs80_tape.cpp \
	src/plugins/machines/trs80/test/test_trs80_addons.cpp \
	src/plugins/machines/trs80/test/test_trs80_roms.cpp \
	src/plugins/devices/vdc8563/test/test_vdc8563.cpp \
	src/plugins/devices/ym2151/test/test_ym2151.cpp \
	src/plugins/6502/test/test_disasm6502.cpp \
	src/plugins/6502/test/test_assembler6502.cpp \
	src/plugins/6502/test/test_cpu6510_io.cpp \
	src/plugins/machines/vic20/test/test_vic20_integration.cpp \
	src/plugins/machines/c64/test/test_c64_integration.cpp \
	src/plugins/machines/pet/test/test_pet_integration.cpp \
	src/plugins/cbm-loader/test/test_cbm_loader.cpp \
	src/plugins/cbm-loader/test/test_c64_cart.cpp \
	src/plugins/cbm-loader/test/test_disk_formats.cpp \
	src/plugins/devices/pet_video/test/test_pet_video.cpp \
	src/plugins/devices/pia6520/test/test_pia6520.cpp \
	src/plugins/devices/via6522/test/test_via6522.cpp \
	src/plugins/devices/drive1541/test/test_drive1541.cpp \
	src/plugins/devices/antic/test/test_antic.cpp \
	src/plugins/devices/gtia/test/test_gtia.cpp \
	src/plugins/devices/pokey/test/test_pokey.cpp \
	src/plugins/devices/vera/test/test_vera.cpp \
	src/plugins/devices/ted/test/test_ted.cpp \
	src/plugins/devices/vera/test/test_sdcard_spi.cpp \
	src/plugins/machines/atari/test/test_atari_machine.cpp \
	src/plugins/devices/cia6526/test/test_cia6526.cpp \
	src/plugins/devices/virtual_iec/test/test_virtual_iec.cpp \
	src/plugins/devices/virtual_iec/test/test_iec_d64.cpp \
	src/plugins/cbm-hle/test/test_kernal_hle.cpp \
	src/plugins/devices/f018b_dma/test/test_f018b_dma.cpp \
	src/plugins/devices/audio_dma/test/test_audio_dma.cpp \
	src/plugins/devices/opl2/test/test_opl2.cpp \
	src/plugins/devices/mega65_audio_mixer/test/test_audio_mixer.cpp \
	src/plugins/devices/mega65_vdc/test/test_vdc_sim.cpp \
	src/plugins/devices/mega65_ethernet/test/test_mega65_ethernet.cpp \
	src/plugins/devices/mega65_ethernet/test/test_user_net.cpp \
	src/plugins/devices/map_mmu/test/test_map_mmu.cpp \
	src/plugins/devices/map_mmu/test/test_key_register.cpp \
	src/plugins/devices/map_mmu/test/test_c64_bank_controller.cpp \
	src/plugins/devices/vic4/test/test_vic4.cpp \
	src/plugins/machines/mega65/test/test_mega65_map.cpp \
	src/plugins/machines/mega65/test/test_mega65_integration.cpp \
	src/plugins/machines/mega65/test/test_mega65_keyboard.cpp \
	src/plugins/machines/mega65/test/test_mega65_io_accuracy.cpp \
	tests/src/test_cbm_disk_images.cpp \
	tests/src/test_d81_directory_listing.cpp \
	tests/src/test_plugin_validation.cpp \
	tests/src/test_ffd0_bug.cpp \
	tests/src/test_mega65_chips.cpp \
	src/plugins/devices/sid_pair/test/test_sid_pair.cpp \
	src/plugins/devices/sid6581/test/test_combined_waveforms.cpp \
	src/plugins/devices/sid6581/test/test_sid_filter.cpp \
	src/plugins/devices/sid6581/test/test_sid_inspect.cpp \
	src/plugins/devices/sid6581/test/test_sid_cycle.cpp \
	src/plugins/devices/sid6581/test/test_sid_writeback.cpp \
	src/plugins/devices/sid6581/test/test_soft_clip_distortion.cpp \
	src/plugins/devices/sid6581/test/test_spectral_analyzer.cpp \
	tests/src/test_sid_filter_integration.cpp \
	src/libdebug/test/test_stack_trace.cpp \
	src/libdebug/test/test_breakpoint_list.cpp \
	src/libdebug/test/test_frame_analyzer.cpp \
	src/libdebug/test/test_lua_event_registry.cpp \
	tests/src/test_mcp_integration.cpp \
	src/libtoolchain/test/test_source_map.cpp \
	src/libtoolchain/test/test_basic_tokenizer.cpp \
	src/libtoolchain/test/test_gfx_decode.cpp \
	src/libproject/test/test_project.cpp \
	src/plugins/cbm-loader/test/test_tap_parser.cpp \
	src/plugins/devices/mega65_math/test/test_mega65_math.cpp \
	src/plugins/devices/mega65_rtc/test/test_mega65_rtc.cpp \
	src/plugins/devices/mega65_hypervisor/test/test_hypervisor.cpp \
	src/plugins/devices/sdcard/test/test_f011.cpp \
	src/plugins/devices/datasette/test/test_datasette.cpp \
	src/plugins/devices/crtc6545/test/test_crtc6545.cpp \
	src/libcore/test/test_sim_config.cpp \
	src/plugins/45gs02/test/test_cpu45gs02.cpp \
	src/plugins/45gs02/test/test_neg_prefix_flags.cpp \
	src/plugins/45gs02/test/test_neg_prefix_modes.cpp \
	src/plugins/45gs02/test/test_ca45_assemble_line.cpp \
	src/plugins/devices/vic2/test/test_vic2_unit.cpp \
	src/plugins/devices/c64_pla/test/test_c64_pla.cpp \
	src/plugins/devices/reu/test/test_reu.cpp \
	src/plugins/devices/georam/test/test_georam.cpp \
	src/plugins/devices/u64_turbo/test/test_u64_turbo.cpp \
	src/plugins/devices/u64_sids/test/test_u64_sids.cpp \
	src/plugins/devices/u64_cmdif/test/test_u64_cmdif.cpp \
	src/plugins/devices/vic3/test/test_vic3.cpp \
	src/plugins/devices/virtual_iec/test/test_virtual_iec_unit.cpp \
	tests/src/test_cross_validation.cpp \
	tests/src/test_sid_filter_xemu_validation.cpp \
	tests/src/test_xemu_integration_suite.cpp \
	src/cli/test/test_sid_program_generation.cpp

LIBDEBUG_TEST_SRCS = src/libdebug/test/test_breakpoints.cpp \
	src/libdebug/test/test_o45_symbol_parser.cpp
LIBCORE_TEST_SRCS = src/libcore/test/test_c_compatibility.c
PLUGINLOADER_TEST_SRCS = src/plugin_loader/test/test_plugin_extension.cpp
PLUGIN_VICEIMPORTER_TEST_SRCS = src/plugins/viceImporter/test/test_vice_importer.cpp
PLUGIN_MEGA65IMPORTER_TEST_SRCS = src/plugins/mega65Importer/test/test_mega65_importer.cpp
PLUGIN_VIC2_TEST_SRCS = src/plugins/devices/vic2/test/test_c64_video.cpp \
	src/plugins/devices/vic2/test/test_c64_boot_screen.cpp



# Test-related objects (excluding plugin entry points to avoid multiple mmemuPluginInit definitions)
ALL_PLUGIN_OBJS = src/plugins/6502/main/cpu6502.o \
	src/plugins/devices/wd17xx/main/wd17xx.o \
	src/plugins/devices/wd17xx/main/floppy_disk.o \
	src/plugins/machines/x16/main/x16_i2c.o \
	src/plugins/machines/x16/main/x16_hostfs.o \
	src/plugins/devices/ieee488/main/cbm_host_dos.o \
	src/plugins/devices/ieee488/main/ieee488_bus.o \
	src/plugins/devices/ieee488/main/cbm_image_dos.o \
	src/plugins/devices/ieee488/main/imd_disk.o \
	src/plugins/machines/plus4/main/machine_plus4.o \
	src/plugins/machines/c128/main/machine_c128.o \
	src/plugins/machines/c128/main/c128_carts.o \
	src/plugins/z80/main/cpu_z80.o \
	src/plugins/8085/main/cpu8085.o \
	src/plugins/8085/main/opcodes8085.o \
	src/plugins/8085/main/asm8085.o \
	src/plugins/6809/main/cpu6809.o \
	src/plugins/6809/main/cpu6309.o \
	src/plugins/6801/main/cpu6801.o \
	src/plugins/6801/main/asm6801.o \
	src/plugins/machines/mc10/main/machine_mc10.o \
	src/plugins/machines/mc10/main/mc10_cart.o \
	src/plugins/devices/ef9345/main/ef9345.o \
	src/plugins/arm/main/cpu_arm2.o \
	src/plugins/65816/main/cpu65816.o \
	src/plugins/devices/riot6532/main/riot6532.o \
	src/plugins/devices/tia/main/tia.o \
	src/plugins/devices/tia/main/tia_objects.o \
	src/plugins/devices/tia/main/tia_palette.o \
	src/plugins/machines/atari2600/main/machine_a2600.o \
	src/plugins/machines/nes/main/machine_nes.o \
	src/plugins/machines/nes/main/nes_cpu.o \
	src/plugins/machines/nes/main/nes_ppu.o \
	src/plugins/machines/nes/main/nes_apu.o \
	src/plugins/machines/nes/main/nes_cart.o \
	src/plugins/machines/snes/main/spc700.o \
	src/plugins/machines/snes/main/snes_dsp.o \
	src/plugins/machines/snes/main/snes_necdsp.o \
	src/plugins/machines/snes/main/snes_gsu.o \
	src/plugins/machines/snes/main/snes_sa1.o \
	src/plugins/machines/snes/main/snes_cx4.o \
	src/plugins/machines/snes/main/snes_cx4_rom.o \
	src/plugins/machines/snes/main/snes_sdd1.o \
	src/plugins/machines/snes/main/snes_sdd1_decomp.o \
	src/plugins/machines/snes/main/snes_spc7110.o \
	src/plugins/machines/snes/main/snes_obc1.o \
	src/plugins/machines/snes/main/snes_st018.o \
	src/plugins/machines/snes/main/snes_bsx.o \
	src/plugins/machines/snes/main/snes_msu1.o \
	src/plugins/machines/snes/main/snes_sgb.o \
	src/plugins/machines/gameboy/main/gameboy.o \
	src/plugins/machines/gameboy/main/gb_cpu.o \
	src/plugins/machines/gameboy/main/gb_ppu.o \
	src/plugins/machines/gameboy/main/gb_apu.o \
	src/plugins/machines/gameboy/main/gb_cart.o \
	src/plugins/machines/gameboy/main/machine_gameboy.o \
	src/plugins/machines/gameboy/main/sm83_core.o \
	src/plugins/machines/gameboy/main/sm83_disasm.o \
	src/plugins/machines/gameboy/main/sm83_asm.o \
	src/plugins/machines/snes/main/snes_apu.o \
	src/plugins/machines/snes/main/snes_ppu.o \
	src/plugins/machines/snes/main/machine_snes.o \
	src/plugins/machines/apple2/main/machine_apple2.o \
	src/plugins/machines/apple2/main/machine_apple2gs.o \
	src/plugins/machines/apple2/main/gs_drive35.o \
	src/plugins/machines/apple2/main/gs_smartport.o \
	src/plugins/machines/apple2/main/gs_doc.o \
	src/plugins/machines/apple2/main/gs_scc.o \
	src/plugins/machines/apple2/main/smartport_bus.o \
	src/plugins/machines/apple2/main/mockingboard.o \
	src/plugins/machines/apple2/main/super_serial.o \
	src/plugins/machines/apple2/main/mouse_card.o \
	src/plugins/machines/apple2/main/disk2.o \
	src/plugins/devices/apple2_video/main/apple2_video.o \
	src/plugins/machines/bbc/main/machine_bbc.o \
	src/plugins/machines/bbc/main/bbc_via.o \
	src/plugins/devices/sn76489/main/sn76489.o \
	src/plugins/machines/bbc/main/bbc_disc.o \
	src/plugins/machines/bbc/main/bbc_tape.o \
	src/plugins/machines/bbc/main/bbc_tube.o \
	src/plugins/machines/bbc/main/machine_electron.o \
	src/plugins/devices/bbc_video/main/bbc_video.o \
	src/plugins/machines/spectrum/main/machine_spectrum.o \
	src/plugins/machines/spectrum/main/spectrum_tape.o \
	src/plugins/devices/spectrum_ay/main/spectrum_ay.o \
	src/plugins/machines/spectrum/main/spi_sd_card.o \
	src/plugins/machines/coco/main/machine_coco.o \
	src/plugins/machines/coco/main/coco_cart.o \
	src/plugins/machines/coco/main/coco_storage.o \
	src/plugins/machines/coco/main/coco_addons.o \
	src/plugins/devices/tms7000/main/tms7000.o \
	src/plugins/devices/sp0256/main/sp0256.o \
	src/plugins/devices/coco_sdc/main/coco_sdc.o \
	src/plugins/devices/xt_hdc/main/xt_hdc.o \
	src/plugins/devices/drivewire/main/drivewire_server.o \
	src/plugins/devices/coco_tape/main/coco_tape.o \
	src/plugins/machines/coco/main/machine_dragon.o \
	src/plugins/machines/coco/main/dragon_dos.o \
	src/plugins/machines/coco/main/coco_paks.o \
	src/plugins/machines/coco/main/dragon_pro.o \
	src/plugins/machines/coco/main/machine_coco3.o \
	src/plugins/devices/gime/main/gime.o \
	src/plugins/devices/gime/main/gime_font.o \
	src/plugins/machines/trs80/main/machine_trs80.o \
	src/plugins/machines/trs80/main/trs80_system.o \
	src/plugins/machines/trs80/main/trs80_font.o \
	src/plugins/machines/trs80/main/trs80_tape.o \
	src/plugins/machines/trs80/main/trs80_serial.o \
	src/plugins/machines/trs80/main/trs80_hard.o \
	src/plugins/machines/trs80/main/trs80_stringy.o \
	src/plugins/devices/mc6847/main/mc6847.o \
	src/plugins/devices/mc6847/main/mc6847_font.o \
	src/plugins/devices/mc6883/main/mc6883.o \
	src/plugins/devices/mc6821/main/mc6821.o \
	src/plugins/devices/serial_endpoint/main/serial_endpoint.o \
	src/plugins/devices/hd44102/main/hd44102.o \
	src/plugins/devices/hd44102/main/m100_lcd.o \
	src/plugins/devices/hd61830/main/hd61830.o \
	src/plugins/devices/hd61830/main/hd61830_font.o \
	src/plugins/devices/i8155/main/i8155.o \
	src/plugins/devices/i8251/main/i8251.o \
	src/plugins/machines/m100/main/machine_m100.o \
	src/plugins/machines/m100/main/m100_system.o \
	src/plugins/machines/m100/main/pc8201.o \
	src/plugins/machines/m100/main/kyocera_keys.o \
	src/plugins/devices/im6402/main/im6402.o \
	src/plugins/devices/upd1990a/main/upd1990a.o \
	src/plugins/devices/rp5c01/main/rp5c01.o \
	src/plugins/devices/tpdd/main/tpdd.o \
	src/plugins/devices/mc14412/main/mc14412.o \
	src/plugins/devices/barcode/main/barcode_wand.o \
	src/plugins/devices/rampac/main/rampac.o \
	src/plugins/devices/rex/main/rex.o \
	src/plugins/devices/rex/main/rexcpm.o \
	src/plugins/devices/dvi/main/dvi.o \
	src/plugins/z80/main/disasm_z80.o \
	src/plugins/devices/vdc8563/main/vdc8563.o \
	src/plugins/devices/iec_drive/main/iec_drive.o \
	src/plugins/devices/drive1541/main/drive1541.o \
	src/plugins/devices/drive1541/main/gcr.o \
	src/plugins/devices/drive1541/main/p64.o \
	src/plugins/devices/acia6551/main/acia6551.o \
	src/plugins/devices/acia6551/main/hayes_modem.o \
	src/plugins/machines/x16/main/machine_x16.o \
	src/plugins/devices/ym2151/main/ym2151.o \
	src/third_party/ymfm/ymfm_opm.o \
	src/plugins/6502/main/cpu6502_cmos.o \
	src/plugins/6502/main/cpu6510.o \
	src/plugins/6502/main/disassembler_6502.o \
	src/plugins/6502/main/assembler_6502.o \
	src/plugins/6502/main/kickassembler.o \
	src/plugins/45gs02/main/cpu45gs02.o \
	src/plugins/45gs02/main/ca45_assembler.o \
	src/plugins/devices/via6522/main/via6522.o \
	src/plugins/devices/vic6560/main/vic6560.o \
	src/plugins/devices/kbd_vic20/main/kbd_vic20.o \
	src/plugins/viceImporter/main/rom_discovery.o \
	src/plugins/viceImporter/main/rom_importer.o \
	src/plugins/mega65Importer/main/rom_discovery.o \
	src/plugins/mega65Importer/main/rom_importer.o \
	src/plugins/devices/c64_pla/main/c64_pla.o \
	src/plugins/devices/reu/main/reu.o \
	src/plugins/devices/georam/main/georam.o \
	src/plugins/devices/u64_turbo/main/u64_turbo.o \
	src/plugins/devices/u64_sids/main/u64_sids.o \
	src/plugins/devices/u64_cmdif/main/u64_cmdif.o \
	src/plugins/devices/u64_cmdif/main/ultimate_dos.o \
	src/plugins/devices/u64_cmdif/main/cbm_image_dir.o \
	src/plugins/devices/u64_cmdif/main/network_target.o \
	src/plugins/devices/u64_cmdif/main/softiec_target.o \
	src/plugins/devices/u64_cmdif/main/http_target.o \
	src/plugins/devices/cia6526/main/cia6526.o \
	src/plugins/devices/vic2/main/vic2.o \
	src/plugins/devices/sid6581/main/sid6581.o \
	src/plugins/devices/sid6581/main/sid_voice.o \
	src/plugins/devices/sid6581/main/combined_waveforms.o \
	src/plugins/devices/sid6581/main/spectral_analyzer.o \
	src/plugins/devices/sid6581/main/sid_validation_suite.o \
	src/plugins/devices/sid_pair/main/sid_pair.o \
	src/plugins/devices/datasette/main/datasette.o \
	src/plugins/cbm-loader/main/tap_parser.o \
	src/plugins/machines/c64/main/kbd_c64.o \
	src/plugins/devices/pia6520/main/pia6520.o \
	src/plugins/cbm-loader/main/prg_loader.o \
	src/plugins/cbm-loader/main/crt_parser.o \
	src/plugins/cbm-loader/main/cbm_cart_handler.o \
	src/plugins/cbm-loader/main/c64_cart.o \
	src/plugins/cbm-loader/main/cbm_sector_disk.o \
	src/plugins/cbm-loader/main/d64_parser.o \
	src/plugins/cbm-loader/main/g64_parser.o \
	src/plugins/cbm-loader/main/t64_parser.o \
	src/plugins/cbm-loader/main/disk_loader.o \
	src/plugins/devices/crtc6545/main/crtc6545.o \
	src/plugins/devices/pet_video/main/pet_video.o \
	src/plugins/devices/keyboard/main/keyboard_matrix_pet.o \
	src/plugins/devices/keyboard/main/keyboard_matrix_mega65.o \
	src/plugins/devices/keyboard/main/mega65_ps2_keys.o \
	src/plugins/devices/antic/main/antic.o \
	src/plugins/devices/gtia/main/gtia.o \
	src/plugins/devices/pokey/main/pokey.o \
	src/plugins/devices/vera/main/vera.o \
	src/plugins/devices/vera/main/vera_psg.o \
	src/plugins/devices/vera/main/sdcard_spi.o \
	src/plugins/devices/vera/main/vera_pcm.o \
	src/plugins/devices/ted/main/ted.o \
	src/plugins/devices/ted/main/ted_video.o \
	src/plugins/devices/ted/main/ted_sound.o \
	src/plugins/machines/atari/main/machine_atari.o \
	src/plugins/machines/atari/main/atari_sio.o \
	src/plugins/machines/atari/main/atari_cart.o \
	src/plugins/devices/virtual_iec/main/virtual_iec.o \
	src/plugins/devices/f018b_dma/main/f018b_dma.o \
	src/plugins/devices/audio_dma/main/audio_dma.o \
	src/plugins/devices/opl2/main/opl2.o \
	src/plugins/devices/map_mmu/main/map_mmu.o \
	src/plugins/devices/map_mmu/main/key_register.o \
	src/plugins/devices/map_mmu/main/c64_bank_controller.o \
	src/plugins/devices/vic3/main/vic3.o \
	src/plugins/devices/vic4/main/vic4.o \
	src/plugins/devices/mega65_math/main/mega65_math.o \
	src/plugins/devices/mega65_hypervisor/main/hypervisor_regs.o \
	src/plugins/devices/mega65_hypervisor/main/hdos_handler.o \
	src/plugins/devices/sdcard/main/sdcard.o \
	src/plugins/devices/sdcard/main/f011.o \
	src/plugins/devices/mega65_rtc/main/mega65_rtc.o \
	src/plugins/devices/mega65_io/main/mega65_io_stub.o \
	src/plugins/devices/mega65_io/main/mega65_key_tables.o \
	src/plugins/devices/buffered_uart/main/buffered_uart.o \
	src/plugins/devices/mega65_audio_mixer/main/audio_mixer.o \
	src/plugins/devices/mega65_vdc/main/vdc_sim.o \
	src/plugins/devices/mega65_ethernet/main/mega65_ethernet.o \
	src/plugins/devices/mega65_ethernet/main/user_net.o \
	src/plugins/devices/hyper_serial/main/hyper_serial.o \
	src/plugins/devices/exit_trap/main/exit_trap.o \
	src/plugins/machines/mega65/main/machine_mega65.o \
	src/plugins/machines/mega65/main/mega65_mouse_input.o \
	src/plugins/cbm-hle/main/kernal_hle.o \
	src/cli/main/xemu_bridge.o \
	src/cli/main/sid_test_programs.o
REGISTRY_OBJS = src/cli/main/cli_interpreter.o \
	src/cli/main/plugin_command_registry.o \
	src/mcp/main/plugin_tool_registry.o \
	src/mcp/main/main_test.o \
	src/gui/main/gui_utils.o \
	src/gui/main/plugin_pane_manager.o \
	src/gui/main/dock_layout.o

TEST_OBJS = $(TEST_SRCS:.cpp=.o) \
            $(LIBDEBUG_TEST_SRCS:.cpp=.o) \
            $(LIBCORE_TEST_SRCS:.c=.o) \
            $(PLUGINLOADER_TEST_SRCS:.cpp=.o) \
            $(PLUGIN_VICEIMPORTER_TEST_SRCS:.cpp=.o) \
            $(PLUGIN_MEGA65IMPORTER_TEST_SRCS:.cpp=.o) \
            $(PLUGIN_VIC2_TEST_SRCS:.cpp=.o) \
	$(sort $(ALL_PLUGIN_OBJS)) \
	$(REGISTRY_OBJS)
TEST_BIN  = $(BINDIR)/mmemu-test

# Objects
LIBMEM_OBJS       = $(LIBMEM_SRCS:.cpp=.o)
LIBCORE_OBJS      = $(LIBCORE_SRCS:.cpp=.o)
LIBDEVICES_OBJS   = $(LIBDEVICES_SRCS:.cpp=.o)
LIBTOOLCHAIN_OBJS = $(LIBTOOLCHAIN_SRCS:.cpp=.o)
LIBPROJECT_OBJS   = $(LIBPROJECT_SRCS:.cpp=.o)
LIBDEBUG_OBJS     = $(LIBDEBUG_SRCS:.cpp=.o)
LIBPLUGINS_OBJS   = $(LIBPLUGINS_SRCS:.cpp=.o)

PLUGIN_6502_OBJS  = $(PLUGIN_6502_SRCS:.cpp=.o)
PLUGIN_45GS02_OBJS = $(PLUGIN_45GS02_SRCS:.cpp=.o)
PLUGIN_HYPERSERIAL_OBJS = $(PLUGIN_HYPERSERIAL_SRCS:.cpp=.o)
PLUGIN_VIA6522_OBJS = $(PLUGIN_VIA6522_SRCS:.cpp=.o)
PLUGIN_VIC6560_OBJS = $(PLUGIN_VIC6560_SRCS:.cpp=.o)
PLUGIN_KBDVIC20_OBJS = $(PLUGIN_KBDVIC20_SRCS:.cpp=.o)
PLUGIN_VIC20_CORE_OBJS = $(PLUGIN_VIC20_CORE_SRCS:.cpp=.o)
PLUGIN_VIC20_GUI_OBJS  = src/plugins/machines/vic20/main/plugin_init.o
PLUGIN_VICEIMPORTER_OBJS = $(PLUGIN_VICEIMPORTER_SRCS:.cpp=.o)
PLUGIN_MEGA65IMPORTER_OBJS = $(PLUGIN_MEGA65IMPORTER_SRCS:.cpp=.o)
PLUGIN_C64PLA_OBJS   = $(PLUGIN_C64PLA_SRCS:.cpp=.o)
PLUGIN_REU_OBJS      = $(PLUGIN_REU_SRCS:.cpp=.o)
PLUGIN_GEORAM_OBJS   = $(PLUGIN_GEORAM_SRCS:.cpp=.o)
PLUGIN_U64_TURBO_OBJS = $(PLUGIN_U64_TURBO_SRCS:.cpp=.o)
PLUGIN_U64_SIDS_OBJS = $(PLUGIN_U64_SIDS_SRCS:.cpp=.o)
PLUGIN_U64_CMDIF_OBJS = $(PLUGIN_U64_CMDIF_SRCS:.cpp=.o)
PLUGIN_MOUSE1351_OBJS = $(PLUGIN_MOUSE1351_SRCS:.cpp=.o)
PLUGIN_PADDLES_OBJS = $(PLUGIN_PADDLES_SRCS:.cpp=.o)
PLUGIN_ACIA6551_OBJS = $(PLUGIN_ACIA6551_SRCS:.cpp=.o)
PLUGIN_CIA6526_OBJS  = $(PLUGIN_CIA6526_SRCS:.cpp=.o)
PLUGIN_WD17XX_OBJS   = $(PLUGIN_WD17XX_SRCS:.cpp=.o)
PLUGIN_VIC2_OBJS   = $(PLUGIN_VIC2_SRCS:.cpp=.o)
PLUGIN_VIC3_OBJS   = $(PLUGIN_VIC3_SRCS:.cpp=.o)
PLUGIN_VIC4_OBJS   = $(PLUGIN_VIC4_SRCS:.cpp=.o)
PLUGIN_SID6581_OBJS = $(PLUGIN_SID6581_SRCS:.cpp=.o)

PLUGIN_C64_CORE_OBJS = $(PLUGIN_C64_CORE_SRCS:.cpp=.o)
PLUGIN_C64_GUI_OBJS  = src/plugins/machines/c64/main/plugin_init.o
PLUGIN_PIA6520_OBJS  = $(PLUGIN_PIA6520_SRCS:.cpp=.o)
PLUGIN_IEEE488_OBJS  = $(PLUGIN_IEEE488_SRCS:.cpp=.o)
PLUGIN_PLUS4_OBJS  = $(PLUGIN_PLUS4_SRCS:.cpp=.o)
PLUGIN_C128_OBJS   = $(PLUGIN_C128_SRCS:.cpp=.o)
PLUGIN_Z80_OBJS    = $(PLUGIN_Z80_SRCS:.cpp=.o)
PLUGIN_8085_OBJS   = $(PLUGIN_8085_SRCS:.cpp=.o)
PLUGIN_M100_OBJS   = $(PLUGIN_M100_SRCS:.cpp=.o)
PLUGIN_6809_OBJS   = $(PLUGIN_6809_SRCS:.cpp=.o)
PLUGIN_6801_OBJS   = $(PLUGIN_6801_SRCS:.cpp=.o)
PLUGIN_MC10_OBJS   = $(PLUGIN_MC10_SRCS:.cpp=.o)
PLUGIN_ARM_OBJS    = $(PLUGIN_ARM_SRCS:.cpp=.o)
PLUGIN_65816_OBJS  = $(PLUGIN_65816_SRCS:.cpp=.o)
PLUGIN_A2600_OBJS  = $(PLUGIN_A2600_SRCS:.cpp=.o)
PLUGIN_NES_OBJS    = $(PLUGIN_NES_SRCS:.cpp=.o)
PLUGIN_SNES_OBJS   = $(PLUGIN_SNES_SRCS:.cpp=.o)
PLUGIN_GAMEBOY_OBJS = $(PLUGIN_GAMEBOY_SRCS:.cpp=.o)
PLUGIN_APPLE2_OBJS = $(PLUGIN_APPLE2_SRCS:.cpp=.o)
PLUGIN_BBC_OBJS    = $(PLUGIN_BBC_SRCS:.cpp=.o)
PLUGIN_SPECTRUM_OBJS = $(PLUGIN_SPECTRUM_SRCS:.cpp=.o)
PLUGIN_COCO_OBJS   = $(PLUGIN_COCO_SRCS:.cpp=.o)
PLUGIN_TRS80_OBJS  = $(PLUGIN_TRS80_SRCS:.cpp=.o)
PLUGIN_CBMLOADER_OBJS = $(PLUGIN_CBMLOADER_SRCS:.cpp=.o)
PLUGIN_CRTC6545_OBJS = $(PLUGIN_CRTC6545_SRCS:.cpp=.o)
PLUGIN_PETVIDEO_OBJS = $(PLUGIN_PETVIDEO_SRCS:.cpp=.o)
PLUGIN_PET_OBJS      = $(PLUGIN_PET_SRCS:.cpp=.o)

PLUGIN_ANTIC_OBJS = $(PLUGIN_ANTIC_SRCS:.cpp=.o)
PLUGIN_GTIA_OBJS = $(PLUGIN_GTIA_SRCS:.cpp=.o)
PLUGIN_SERIAL_ENDPOINT_OBJS = $(PLUGIN_SERIAL_ENDPOINT_SRCS:.cpp=.o)
PLUGIN_SPECTRUM_AY_OBJS = $(PLUGIN_SPECTRUM_AY_SRCS:.cpp=.o)
PLUGIN_SN76489_OBJS = $(PLUGIN_SN76489_SRCS:.cpp=.o)
PLUGIN_COCO_TAPE_OBJS = $(PLUGIN_COCO_TAPE_SRCS:.cpp=.o)
PLUGIN_MC6847_OBJS = $(PLUGIN_MC6847_SRCS:.cpp=.o)
PLUGIN_DATASETTE_OBJS = $(PLUGIN_DATASETTE_SRCS:.cpp=.o)
PLUGIN_POKEY_OBJS = $(PLUGIN_POKEY_SRCS:.cpp=.o)
PLUGIN_VERA_OBJS = $(PLUGIN_VERA_SRCS:.cpp=.o)
PLUGIN_TED_OBJS = $(PLUGIN_TED_SRCS:.cpp=.o)
PLUGIN_VIRTUALIEC_OBJS = $(PLUGIN_VIRTUALIEC_SRCS:.cpp=.o)
PLUGIN_DRIVE1541_OBJS = $(PLUGIN_DRIVE1541_SRCS:.cpp=.o)
PLUGIN_F018B_DMA_OBJS = $(PLUGIN_F018B_DMA_SRCS:.cpp=.o)
PLUGIN_AUDIODMA_OBJS = $(PLUGIN_AUDIODMA_SRCS:.cpp=.o)
PLUGIN_OPL2_OBJS = $(PLUGIN_OPL2_SRCS:.cpp=.o)
PLUGIN_MAP_MMU_OBJS = $(PLUGIN_MAP_MMU_SRCS:.cpp=.o)
PLUGIN_SID_PAIR_OBJS = $(PLUGIN_SID_PAIR_SRCS:.cpp=.o)
PLUGIN_MEGA65_OBJS = $(PLUGIN_MEGA65_SRCS:.cpp=.o)
PLUGIN_ATARI_OBJS = $(PLUGIN_ATARI_SRCS:.cpp=.o)
PLUGIN_X16_OBJS = $(PLUGIN_X16_SRCS:.cpp=.o)
PLUGIN_EXIT_TRAP_OBJS = $(PLUGIN_EXIT_TRAP_SRCS:.cpp=.o)
PLUGIN_MEGA65_MATH_OBJS = $(PLUGIN_MEGA65_MATH_SRCS:.cpp=.o)
PLUGIN_CBMHLE_OBJS = $(PLUGIN_CBMHLE_SRCS:.cpp=.o)

GUI_OBJS = $(GUI_SRCS:.cpp=.o)

CLI_OBJS = $(CLI_SRCS:.cpp=.o)
CLI_OBJS_FOR_TEST = $(filter-out src/cli/main/main.o,$(CLI_OBJS))
MCP_OBJS = $(MCP_SRCS:.cpp=.o)

# CLI objects the other binaries link too (listed as prerequisites so a
# clean `make gui`, `make mcp` or `make test` builds them, #394)
GUI_CLI_OBJS = src/cli/main/lua_engine.o src/cli/main/vice_snapshot.o
MCP_CLI_OBJS = src/cli/main/lua_engine.o
TEST_CLI_OBJS = src/cli/main/lua_engine.o src/cli/main/vice_snapshot.o \
	src/cli/main/hardware_test_bridge.o src/cli/main/cross_validation_runner.o

# Binaries
CLI_BIN = $(BINDIR)/mmemu-cli
GUI_BIN = $(BINDIR)/mmemu-gui
MCP_BIN = $(BINDIR)/mmemu-mcp
TEST_RUNNER_BIN = $(BINDIR)/mmemu-test-runner

PLUGINS = $(LIBDIR)/mmemu-plugin-6502.so \
	$(LIBDIR)/mmemu-plugin-45gs02.so \
	$(LIBDIR)/mmemu-plugin-hyper-serial.so \
	$(LIBDIR)/mmemu-plugin-via6522.so \
	$(LIBDIR)/mmemu-plugin-vic6560.so \
	$(LIBDIR)/mmemu-plugin-vic20.so \
	$(LIBDIR)/mmemu-plugin-kbd-vic20.so \
	$(LIBDIR)/mmemu-plugin-vice-importer.so \
	$(LIBDIR)/mmemu-plugin-mega65-importer.so \
	$(LIBDIR)/mmemu-plugin-c64-pla.so \
	$(LIBDIR)/mmemu-plugin-reu.so \
	$(LIBDIR)/mmemu-plugin-georam.so \
	$(LIBDIR)/mmemu-plugin-u64-turbo.so \
	$(LIBDIR)/mmemu-plugin-u64-sids.so \
	$(LIBDIR)/mmemu-plugin-u64-cmdif.so \
	$(LIBDIR)/mmemu-plugin-mouse1351.so \
	$(LIBDIR)/mmemu-plugin-paddles.so \
	$(LIBDIR)/mmemu-plugin-acia6551.so \
	$(LIBDIR)/mmemu-plugin-wd17xx.so \
	$(LIBDIR)/mmemu-plugin-cia6526.so \
	$(LIBDIR)/mmemu-plugin-vic2.so \
	$(LIBDIR)/mmemu-plugin-vic3.so \
	$(LIBDIR)/mmemu-plugin-vic4.so \
	$(LIBDIR)/mmemu-plugin-sid6581.so \
	$(LIBDIR)/mmemu-plugin-c64.so \
	$(LIBDIR)/mmemu-plugin-pia6520.so \
	$(LIBDIR)/mmemu-plugin-ieee488.so \
	$(LIBDIR)/mmemu-plugin-plus4.so \
	$(LIBDIR)/mmemu-plugin-c128.so \
	$(LIBDIR)/mmemu-plugin-z80.so \
	$(LIBDIR)/mmemu-plugin-8085.so \
	$(LIBDIR)/mmemu-plugin-m100.so \
	$(LIBDIR)/mmemu-plugin-6809.so \
	$(LIBDIR)/mmemu-plugin-6801.so \
	$(LIBDIR)/mmemu-plugin-mc10.so \
	$(LIBDIR)/mmemu-plugin-arm.so \
	$(LIBDIR)/mmemu-plugin-65816.so \
	$(LIBDIR)/mmemu-plugin-atari2600.so \
	$(LIBDIR)/mmemu-plugin-nes.so \
	$(LIBDIR)/mmemu-plugin-snes.so \
	$(LIBDIR)/mmemu-plugin-gameboy.so \
	$(LIBDIR)/mmemu-plugin-apple2.so \
	$(LIBDIR)/mmemu-plugin-bbc.so \
	$(LIBDIR)/mmemu-plugin-spectrum.so \
	$(LIBDIR)/mmemu-plugin-coco.so \
	$(LIBDIR)/mmemu-plugin-trs80.so \
	$(LIBDIR)/mmemu-plugin-cbm-loader.so \
	$(LIBDIR)/mmemu-plugin-crtc6545.so \
	$(LIBDIR)/mmemu-plugin-pet-video.so \
	$(LIBDIR)/mmemu-plugin-pet.so \
	$(LIBDIR)/mmemu-plugin-antic.so \
	$(LIBDIR)/mmemu-plugin-spectrum-ay.so \
	$(LIBDIR)/mmemu-plugin-sn76489.so \
	$(LIBDIR)/mmemu-plugin-coco-tape.so \
	$(LIBDIR)/mmemu-plugin-mc6847.so \
	$(LIBDIR)/mmemu-plugin-serial-endpoint.so \
	$(LIBDIR)/mmemu-plugin-gtia.so \
	$(LIBDIR)/mmemu-plugin-pokey.so \
	$(LIBDIR)/mmemu-plugin-vera.so \
	$(LIBDIR)/mmemu-plugin-ted.so \
        $(LIBDIR)/mmemu-plugin-datasette.so \
	$(LIBDIR)/mmemu-plugin-virtual-iec.so \
	$(LIBDIR)/mmemu-plugin-drive1541.so \
	$(LIBDIR)/mmemu-plugin-f018b-dma.so \
	$(LIBDIR)/mmemu-plugin-audio-dma.so \
	$(LIBDIR)/mmemu-plugin-opl2.so \
	$(LIBDIR)/mmemu-plugin-map-mmu.so \
	$(LIBDIR)/mmemu-plugin-mega65.so \
	$(LIBDIR)/mmemu-plugin-atari.so \
	$(LIBDIR)/mmemu-plugin-x16.so \
	$(LIBDIR)/mmemu-plugin-exit-trap.so \
	$(LIBDIR)/mmemu-plugin-mega65-math.so \
	$(LIBDIR)/mmemu-plugin-sid-pair.so \
	$(LIBDIR)/mmemu-plugin-cbm-hle.so

LIBS = $(ILIBDIR)/libmem.a $(ILIBDIR)/libcore.a $(ILIBDIR)/libdevices.a \
	$(ILIBDIR)/libtoolchain.a $(ILIBDIR)/libdebug.a $(ILIBDIR)/libplugins.a \
	$(ILIBDIR)/libproject.a

BASE_LIBS = -Wl,--whole-archive -L$(ILIBDIR) -lproject -lplugins -ldebug -ltoolchain -ldevices -lcore -lmem -Wl,--no-whole-archive -ldl -lspdlog -lfmt $(LUA_LIBS) -lz

# ---------------------------------------------------------------------------
# Build rules
# ---------------------------------------------------------------------------

cli: $(CLI_BIN) plugins
gui: $(GUI_BIN) plugins
mcp: $(MCP_BIN) plugins
libs: $(LIBS)
plugins: $(PLUGINS)

$(BINDIR) $(LIBDIR) $(ILIBDIR):
	mkdir -p $@

# Internal Libraries
$(ILIBDIR)/libmem.a: $(LIBMEM_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

$(ILIBDIR)/libcore.a: $(LIBCORE_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

$(ILIBDIR)/libdevices.a: $(LIBDEVICES_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

$(ILIBDIR)/libtoolchain.a: $(LIBTOOLCHAIN_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

$(ILIBDIR)/libdebug.a: $(LIBDEBUG_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

$(ILIBDIR)/libplugins.a: $(LIBPLUGINS_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

$(ILIBDIR)/libproject.a: $(LIBPROJECT_OBJS) | $(ILIBDIR)
	$(AR) rcs $@ $^

# Plugin rules
$(LIBDIR)/mmemu-plugin-6502.so: $(PLUGIN_6502_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-45gs02.so: $(PLUGIN_45GS02_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS) $(CA45_LIBS)

$(LIBDIR)/mmemu-plugin-hyper-serial.so: $(PLUGIN_HYPERSERIAL_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-via6522.so: $(PLUGIN_VIA6522_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vic6560.so: $(PLUGIN_VIC6560_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vic20.so: $(PLUGIN_VIC20_CORE_OBJS) $(PLUGIN_VIC20_GUI_OBJS) $(LIBDIR)/mmemu-plugin-via6522.so $(LIBDIR)/mmemu-plugin-vic6560.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-kbd-vic20.so: $(PLUGIN_KBDVIC20_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vice-importer.so: $(PLUGIN_VICEIMPORTER_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-mega65-importer.so: $(PLUGIN_MEGA65IMPORTER_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-c64-pla.so: $(PLUGIN_C64PLA_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-reu.so: $(PLUGIN_REU_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-georam.so: $(PLUGIN_GEORAM_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-u64-turbo.so: $(PLUGIN_U64_TURBO_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-u64-sids.so: $(PLUGIN_U64_SIDS_OBJS) $(LIBDIR)/mmemu-plugin-sid6581.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-u64-cmdif.so: $(PLUGIN_U64_CMDIF_OBJS) $(LIBDIR)/mmemu-plugin-reu.so $(LIBDIR)/mmemu-plugin-virtual-iec.so $(LIBDIR)/mmemu-plugin-cbm-loader.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(OPENSSL_LIBS) $(PLUGIN_LIBS)

src/plugins/devices/u64_cmdif/main/http_target.o src/plugins/devices/u64_cmdif/test/test_u64_cmdif.o: CXXFLAGS += $(OPENSSL_CXXFLAGS)

$(LIBDIR)/mmemu-plugin-mouse1351.so: $(PLUGIN_MOUSE1351_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-paddles.so: $(PLUGIN_PADDLES_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-acia6551.so: $(PLUGIN_ACIA6551_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-wd17xx.so: $(PLUGIN_WD17XX_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-cia6526.so: $(PLUGIN_CIA6526_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vic2.so: $(PLUGIN_VIC2_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vic3.so: $(PLUGIN_VIC3_OBJS) $(LIBDIR)/mmemu-plugin-vic2.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vic4.so: $(PLUGIN_VIC4_OBJS) $(LIBDIR)/mmemu-plugin-vic2.so $(LIBDIR)/mmemu-plugin-vic3.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-sid6581.so: $(PLUGIN_SID6581_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-c64.so: $(PLUGIN_C64_CORE_OBJS) $(PLUGIN_C64_GUI_OBJS) $(LIBDIR)/mmemu-plugin-c64-pla.so $(LIBDIR)/mmemu-plugin-cia6526.so $(LIBDIR)/mmemu-plugin-sid6581.so $(LIBDIR)/mmemu-plugin-vic2.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-pia6520.so: $(PLUGIN_PIA6520_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-ieee488.so: $(PLUGIN_IEEE488_OBJS) $(LIBDIR)/mmemu-plugin-cbm-loader.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-plus4.so: $(PLUGIN_PLUS4_OBJS) $(LIBDIR)/mmemu-plugin-acia6551.so $(LIBDIR)/mmemu-plugin-cbm-loader.so $(LIBDIR)/mmemu-plugin-datasette.so $(LIBDIR)/mmemu-plugin-ieee488.so $(LIBDIR)/mmemu-plugin-ted.so $(LIBDIR)/mmemu-plugin-virtual-iec.so $(LIBDIR)/mmemu-plugin-6502.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-c128.so: $(PLUGIN_C128_OBJS) $(LIBDIR)/mmemu-plugin-acia6551.so $(LIBDIR)/mmemu-plugin-cbm-loader.so $(LIBDIR)/mmemu-plugin-cia6526.so $(LIBDIR)/mmemu-plugin-datasette.so $(LIBDIR)/mmemu-plugin-georam.so $(LIBDIR)/mmemu-plugin-ieee488.so $(LIBDIR)/mmemu-plugin-reu.so $(LIBDIR)/mmemu-plugin-sid6581.so $(LIBDIR)/mmemu-plugin-vic2.so $(LIBDIR)/mmemu-plugin-virtual-iec.so $(LIBDIR)/mmemu-plugin-6502.so $(LIBDIR)/mmemu-plugin-z80.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-z80.so: $(PLUGIN_Z80_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-8085.so: $(PLUGIN_8085_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-m100.so: $(PLUGIN_M100_OBJS) $(LIBDIR)/mmemu-plugin-coco-tape.so $(LIBDIR)/mmemu-plugin-wd17xx.so $(LIBDIR)/mmemu-plugin-z80.so $(LIBDIR)/mmemu-plugin-8085.so $(LIBDIR)/mmemu-plugin-serial-endpoint.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-6809.so: $(PLUGIN_6809_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-6801.so: $(PLUGIN_6801_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-mc10.so: $(PLUGIN_MC10_OBJS) $(LIBDIR)/mmemu-plugin-coco-tape.so $(LIBDIR)/mmemu-plugin-mc6847.so $(LIBDIR)/mmemu-plugin-6801.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-arm.so: $(PLUGIN_ARM_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-65816.so: $(PLUGIN_65816_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-atari2600.so: $(PLUGIN_A2600_OBJS) $(LIBDIR)/mmemu-plugin-6502.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-nes.so: $(PLUGIN_NES_OBJS) $(LIBDIR)/mmemu-plugin-6502.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-snes.so: $(PLUGIN_SNES_OBJS) $(LIBDIR)/mmemu-plugin-gameboy.so $(LIBDIR)/mmemu-plugin-65816.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-gameboy.so: $(PLUGIN_GAMEBOY_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-apple2.so: $(PLUGIN_APPLE2_OBJS) $(LIBDIR)/mmemu-plugin-acia6551.so $(LIBDIR)/mmemu-plugin-spectrum-ay.so $(LIBDIR)/mmemu-plugin-via6522.so $(LIBDIR)/mmemu-plugin-6502.so $(LIBDIR)/mmemu-plugin-65816.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-bbc.so: $(PLUGIN_BBC_OBJS) $(LIBDIR)/mmemu-plugin-sn76489.so $(LIBDIR)/mmemu-plugin-6502.so $(LIBDIR)/mmemu-plugin-6809.so $(LIBDIR)/mmemu-plugin-arm.so $(LIBDIR)/mmemu-plugin-z80.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS) -lz

$(LIBDIR)/mmemu-plugin-spectrum.so: $(PLUGIN_SPECTRUM_OBJS) $(LIBDIR)/mmemu-plugin-spectrum-ay.so $(LIBDIR)/mmemu-plugin-z80.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-coco.so: $(PLUGIN_COCO_OBJS) $(LIBDIR)/mmemu-plugin-acia6551.so $(LIBDIR)/mmemu-plugin-coco-tape.so $(LIBDIR)/mmemu-plugin-mc6847.so $(LIBDIR)/mmemu-plugin-sn76489.so $(LIBDIR)/mmemu-plugin-spectrum-ay.so $(LIBDIR)/mmemu-plugin-wd17xx.so $(LIBDIR)/mmemu-plugin-6809.so $(LIBDIR)/mmemu-plugin-serial-endpoint.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-trs80.so: $(PLUGIN_TRS80_OBJS) $(LIBDIR)/mmemu-plugin-wd17xx.so $(LIBDIR)/mmemu-plugin-z80.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-cbm-loader.so: $(PLUGIN_CBMLOADER_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-crtc6545.so: $(PLUGIN_CRTC6545_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-pet-video.so: $(PLUGIN_PETVIDEO_OBJS) $(LIBDIR)/mmemu-plugin-crtc6545.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-pet.so: $(PLUGIN_PET_OBJS) $(LIBDIR)/mmemu-plugin-crtc6545.so $(LIBDIR)/mmemu-plugin-pet-video.so $(LIBDIR)/mmemu-plugin-pia6520.so $(LIBDIR)/mmemu-plugin-via6522.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-antic.so: $(PLUGIN_ANTIC_OBJS) $(LIBDIR)/mmemu-plugin-gtia.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-spectrum-ay.so: $(PLUGIN_SPECTRUM_AY_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-sn76489.so: $(PLUGIN_SN76489_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-coco-tape.so: $(PLUGIN_COCO_TAPE_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-mc6847.so: $(PLUGIN_MC6847_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-serial-endpoint.so: $(PLUGIN_SERIAL_ENDPOINT_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-gtia.so: $(PLUGIN_GTIA_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-datasette.so: $(PLUGIN_DATASETTE_OBJS) $(LIBDIR)/mmemu-plugin-cbm-loader.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-pokey.so: $(PLUGIN_POKEY_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-vera.so: $(PLUGIN_VERA_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-ted.so: $(PLUGIN_TED_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-virtual-iec.so: $(PLUGIN_VIRTUALIEC_OBJS) $(LIBDIR)/mmemu-plugin-cbm-loader.so $(LIBDIR)/mmemu-plugin-ieee488.so $(LIBDIR)/mmemu-plugin-drive1541.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-drive1541.so: $(PLUGIN_DRIVE1541_OBJS) $(LIBDIR)/mmemu-plugin-via6522.so $(LIBDIR)/mmemu-plugin-cia6526.so $(LIBDIR)/mmemu-plugin-wd17xx.so $(LIBDIR)/mmemu-plugin-6502.so $(LIBDIR)/mmemu-plugin-ieee488.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-f018b-dma.so: $(PLUGIN_F018B_DMA_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-audio-dma.so: $(PLUGIN_AUDIODMA_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-opl2.so: $(PLUGIN_OPL2_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-map-mmu.so: $(PLUGIN_MAP_MMU_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-mega65.so: $(PLUGIN_MEGA65_OBJS) $(LIBDIR)/mmemu-plugin-45gs02.so $(LIBDIR)/mmemu-plugin-acia6551.so $(LIBDIR)/mmemu-plugin-audio-dma.so $(LIBDIR)/mmemu-plugin-opl2.so $(LIBDIR)/mmemu-plugin-cia6526.so $(LIBDIR)/mmemu-plugin-exit-trap.so $(LIBDIR)/mmemu-plugin-f018b-dma.so $(LIBDIR)/mmemu-plugin-map-mmu.so $(LIBDIR)/mmemu-plugin-mega65-math.so $(LIBDIR)/mmemu-plugin-sid-pair.so $(LIBDIR)/mmemu-plugin-sid6581.so $(LIBDIR)/mmemu-plugin-vic2.so $(LIBDIR)/mmemu-plugin-vic3.so $(LIBDIR)/mmemu-plugin-vic4.so $(LIBDIR)/mmemu-plugin-virtual-iec.so $(LIBDIR)/mmemu-plugin-hyper-serial.so $(LIBDIR)/mmemu-plugin-serial-endpoint.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS) $(CA45_LIBS)

$(LIBDIR)/mmemu-plugin-atari.so: $(PLUGIN_ATARI_OBJS) $(LIBDIR)/mmemu-plugin-6502.so $(LIBDIR)/mmemu-plugin-antic.so $(LIBDIR)/mmemu-plugin-gtia.so $(LIBDIR)/mmemu-plugin-pia6520.so $(LIBDIR)/mmemu-plugin-pokey.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-x16.so: $(PLUGIN_X16_OBJS) $(LIBDIR)/mmemu-plugin-6502.so $(LIBDIR)/mmemu-plugin-ieee488.so $(LIBDIR)/mmemu-plugin-vera.so $(LIBDIR)/mmemu-plugin-via6522.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-exit-trap.so: $(PLUGIN_EXIT_TRAP_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-mega65-math.so: $(PLUGIN_MEGA65_MATH_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-sid-pair.so: $(PLUGIN_SID_PAIR_OBJS) $(LIBDIR)/mmemu-plugin-sid6581.so | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(PLUGIN_LIBS)

$(LIBDIR)/mmemu-plugin-cbm-hle.so: $(PLUGIN_CBMHLE_OBJS) | $(LIBDIR)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(WXLIBS) $(PLUGIN_LIBS)

# Version header (regenerated when git hash changes)
$(VERSION_HDR): VERSION .FORCE
	@NEW='#pragma once\n// Auto-generated by Makefile — do not edit\n#define MMSIM_VERSION "$(VERSION)"\n#define MMSIM_GIT_HASH "$(GIT_HASH)"\n#define MMSIM_VERSION_FULL MMSIM_VERSION "." MMSIM_GIT_HASH\n'; \
	if [ ! -f $@ ] || [ "$$(cat $@)" != "$$(printf '$$NEW')" ]; then \
		printf '%b\n' "$$NEW" > $@; \
	fi
.FORCE:

src/cli/main/main.o: $(VERSION_HDR)
src/mcp/main/main.o: $(VERSION_HDR)

# Binary rules
$(CLI_BIN): $(CLI_OBJS) $(LIBS) | $(BINDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -rdynamic -o $@ $(CLI_OBJS) $(BASE_LIBS)

$(GUI_BIN): $(GUI_OBJS) $(GUI_CLI_OBJS) $(LIBS) | $(BINDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(WXCXXFLAGS) -rdynamic -o $@ $(GUI_OBJS) $(GUI_CLI_OBJS) $(BASE_LIBS) $(WXLIBS) $(SDL2_LIBS) -lasound

$(MCP_BIN): $(MCP_OBJS) $(MCP_CLI_OBJS) $(LIBS) | $(BINDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -rdynamic -o $@ $(MCP_OBJS) $(MCP_CLI_OBJS) $(BASE_LIBS)

# Test runner binary (unified multi-backend test framework)
TEST_RUNNER_OBJS = src/cli/main/test_runner_main.o \
	src/cli/main/unified_test_runner.o \
	src/cli/main/test_report_generator.o \
	src/cli/main/hardware_test_bridge.o \
	src/cli/main/cross_validation_runner.o \
	src/cli/main/lua_engine.o

$(TEST_RUNNER_BIN): $(TEST_RUNNER_OBJS) $(LIBS) | $(BINDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -rdynamic -o $@ $(TEST_RUNNER_OBJS) $(BASE_LIBS)

test-runner: $(TEST_RUNNER_BIN) plugins

$(TEST_BIN): $(TEST_OBJS) $(TEST_CLI_OBJS) $(LIBS) | $(BINDIR)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -DTEST_BUILD -Itests/src -rdynamic -o $@ $(TEST_OBJS) $(TEST_CLI_OBJS) $(CA45_LIBS) $(BASE_LIBS) $(WXLIBS) $(OPENSSL_LIBS) -lasound -lz

src/plugins/45gs02/main/ca45_assembler.o src/plugins/45gs02/test/test_ca45_assemble_line.o: CXXFLAGS += $(CA45_CXXFLAGS)
src/gui/main/host_gamepad.o: CXXFLAGS += $(SDL2_CXXFLAGS)

# Generic rules
%.o: %.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(WXCXXFLAGS) -c -o $@ $<

# Special rule for test objects to include TEST_BUILD
src/%/test/%.o: src/%/test/%.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(WXCXXFLAGS) -DTEST_BUILD -c -o $@ $<

src/mcp/main/main_test.o: src/mcp/main/main.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(WXCXXFLAGS) -DTEST_BUILD -c -o $@ $<

%.o: %.c
	$(CC) $(CFLAGS) $(INCLUDES) -c -o $@ $<

test: $(TEST_BIN) plugins test-mega65 test-mcp test-gdb test-monitor
	./$(TEST_BIN)

test-performance: $(TEST_BIN) plugins
	@echo "Running full test suite with performance profiling..."
	./$(TEST_BIN) -performance

test-mcp: $(MCP_BIN) plugins
	@echo "Running MCP integration tests..."
	python3 src/mcp/test/mcp_test.py

test-gdb: $(CLI_BIN) plugins
	@echo "Running GDB RSP integration tests..."
	python3 src/cli/test/test_gdb_server.py

test-monitor: $(CLI_BIN) plugins
	@echo "Running serial and VICE monitor server tests..."
	python3 src/cli/test/test_monitor_servers.py

test-mega65: $(CLI_BIN) plugins
	@echo "Running 45GS02 Validation Suite..."
	./tests/45gs02/validate.py tests/45gs02/arithmetic.s
	./tests/45gs02/validate.py tests/45gs02/transfers.s
	./tests/45gs02/validate.py tests/45gs02/advanced.s
	./tests/45gs02/validate.py tests/45gs02/quad.s

COVDIR = coverage

COV_CXXFLAGS = -std=c++17 -Wall -Wextra -Wpedantic -Wno-unused-parameter -O0 -g --coverage -fPIC -fvisibility=default -MMD -MP
COV_CFLAGS   = -O0 -g --coverage

coverage:
	@echo "=== Building with coverage instrumentation ==="
	$(MAKE) clean
	$(MAKE) $(TEST_BIN) $(CLI_BIN) plugins CXXFLAGS="$(COV_CXXFLAGS)" CFLAGS="$(COV_CFLAGS)"
	@echo "=== Running unit tests ==="
	-./$(TEST_BIN)
	@echo "=== Running 45GS02 validation ==="
	-$(MAKE) test-mega65
	@echo ""
	@echo "=== Collecting coverage data ==="
	@mkdir -p $(COVDIR)
	@if command -v lcov >/dev/null 2>&1; then \
		lcov --capture --directory src --output-file $(COVDIR)/coverage.info --ignore-errors mismatch; \
		lcov --remove $(COVDIR)/coverage.info '*/test/*' '/usr/*' --output-file $(COVDIR)/coverage.info; \
		genhtml $(COVDIR)/coverage.info --output-directory $(COVDIR)/html; \
		echo ""; \
		echo "=== HTML report: $(COVDIR)/html/index.html ==="; \
	else \
		echo "(lcov not found — generating text summary via gcov)"; \
		find src -name '*.gcno' -exec gcov -r {} + > $(COVDIR)/gcov.log 2>&1; \
		mv *.gcov $(COVDIR)/ 2>/dev/null || true; \
		echo "=== Coverage Summary ==="; \
		awk '/^File.*src\//{file=$$0} /^Lines executed:/{if(file){print file; print $$0; print ""; file=""}}' $(COVDIR)/gcov.log; \
		echo "=== Full details: $(COVDIR)/gcov.log ==="; \
	fi

cppcheck:
	@echo "Running cppcheck..."
	cppcheck --enable=all --suppress=missingIncludeSystem --inline-suppr --quiet --force $(INCLUDES) src

serve: $(MCP_BIN) plugins
	@echo "============================================"
	@echo " mmemu MCP server"
	@echo "============================================"
	@echo ""
	@echo "--- Claude (claude_desktop_config.json or .mcp.json) ---"
	@echo '{'
	@echo '  "mcpServers": {'
	@echo '    "mmemu": {'
	@echo '      "command": "$(CURDIR)/$(MCP_BIN)",'
	@echo '      "args": [],'
	@echo '      "cwd": "$(CURDIR)"'
	@echo '    }'
	@echo '  }'
	@echo '}'
	@echo ""
	@echo "--- Gemini (mcp_config.json) ---"
	@echo '{'
	@echo '  "mcpServers": {'
	@echo '    "mmemu": {'
	@echo '      "command": "$(CURDIR)/$(MCP_BIN)",'
	@echo '      "args": [],'
	@echo '      "cwd": "$(CURDIR)",'
	@echo '      "timeout": 30'
	@echo '    }'
	@echo '  }'
	@echo '}'
	@echo ""
	@echo "============================================"
	@echo "Starting server on stdio..."
	@echo "============================================"
	@exec $(CURDIR)/$(MCP_BIN)

sdk: sdk-python sdk-cpp
	@echo "✓ SDKs built"

sdk-python:
	@echo "============================================"
	@echo " Python SDK (ready to use)"
	@echo "============================================"
	@echo "SDK location: sdk/python/"
	@echo ""
	@echo "Quick start:"
	@echo "  python3 sdk/python/examples/memory_inspector.py --host localhost --port 2000"
	@echo "  python3 sdk/python/examples/breakpoint_manager.py list"
	@echo ""
	@echo "Documentation:"
	@echo "  sdk/python/README.md"
	@echo "  sdk/python/mmemu_serial_monitor.py"

sdk-cpp:
	@echo "============================================"
	@echo " C++ SDK"
	@echo "============================================"
	@mkdir -p sdk/cpp/build
	@cd sdk/cpp/build && cmake .. && $(MAKE) -j $(JOBS)
	@echo ""
	@echo "SDK location: sdk/cpp/"
	@echo ""
	@echo "Quick start:"
	@echo "  ./sdk/cpp/build/memory_inspector --host localhost --port 2000"
	@echo ""
	@echo "Documentation:"
	@echo "  sdk/cpp/README.md (see sdk/cpp/CMakeLists.txt for build config)"

# The docs are GitHub-flavoured Markdown: lists start straight after a
# paragraph line with no blank line between. Pandoc's own "markdown" reader
# needs that blank line, so it folded those lists into run-on paragraphs.
# gfm reads them as GitHub does; -tex_math_dollars keeps "$FF22 .. $2000" literal.
MAN_FROM = gfm-tex_math_dollars

man:
	mkdir -p $(MANDIR)
	@echo "Generating man pages from documentation..."
	@for f in doc/README-*.md; do \
		base=$$(basename $$f .md | sed 's/README-//' | tr '[:upper:]' '[:lower:]'); \
		pandoc -s -f $(MAN_FROM) -t man -M title=mmemu-$$base -M section=7 \
			-M "footer=mmemu $(VERSION)" $$f -o $(MANDIR)/mmemu-$$base.7; \
		tools/man-see-also.sh $$f mmemu-$$base >> $(MANDIR)/mmemu-$$base.7; \
	done
	@pandoc -s -f $(MAN_FROM) -t man -M title=mmemu-iec-protocol -M section=7 \
		-M "footer=mmemu $(VERSION)" doc/iec.md -o $(MANDIR)/mmemu-iec-protocol.7
	@tools/man-see-also.sh doc/iec.md mmemu-iec-protocol >> $(MANDIR)/mmemu-iec-protocol.7
	@pandoc -s -f $(MAN_FROM) -t man -M title=mmemu -M section=1 \
		-M "footer=mmemu $(VERSION)" README.md -o $(MANDIR)/mmemu.1
	@tools/man-see-also.sh README.md mmemu >> $(MANDIR)/mmemu.1

clean:
	rm -rf $(BINDIR) $(LIBDIR) $(ILIBDIR) $(MANDIR) $(COVDIR) sdk/cpp/build
	find src tests -name "*.o" -o -name "*.d" -o -name "*.gcno" -o -name "*.gcda" | xargs rm -f 2>/dev/null; true

# Auto-generated header dependency files (produced by -MMD -MP).
# The leading dash suppresses errors when .d files don't exist yet.
-include $(shell find src tests -name '*.d' 2>/dev/null)
