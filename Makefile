# Mockingboard Pico - single build entry point.
#
# Host targets (fast, no cross toolchain):
#   make / make test   Build + run the host unit suite with the coverage gate.
#   make sim           Alias for the host build + tests.
#
# Firmware targets (need the Pico SDK + arm-none-eabi-gcc + cmake, PICO_SDK_PATH set):
#   make prod                    Full release image (MB YM2612 2A03 SID SID_SAW BRASS STRINGS WOODWIND ORGAN).
#   make prod PACK=YM2612        Just the YM2612 voice.
#   make prod PACK="MB YM2612"   The Mockingboard C sound, then YM2612.
#   make clean         Remove dist/ and the host build artifacts.

FW      := firmware
DIST    := dist
BUILD   := $(DIST)/build
SIM     := sim

# Override the cmake generator with GEN=Ninja if preferred.
GEN ?=
ifneq ($(GEN),)
GEN_ARG := -G "$(GEN)"
endif

.PHONY: all test sim prod clean help

all: test

test sim:
	bash $(SIM)/build.sh

empty :=
space := $(empty) $(empty)

DEFAULT_PACK := MB YM2612 2A03 SID SID_SAW BRASS STRINGS WOODWIND ORGAN
VOICES := $(strip $(if $(filter undefined,$(origin PACK)),$(DEFAULT_PACK),$(PACK)))
VOICE_LIST := $(subst $(space),;,$(VOICES))

prod:
	@test -n "$(VOICES)" || { echo "make prod: PACK lists no voices (MB = the Mockingboard C sound)"; exit 2; }
	cmake -S $(FW) -B $(BUILD)/prod "-DMB_REVOICE_PACK=$(VOICE_LIST)" $(GEN_ARG)
	cmake --build $(BUILD)/prod
	cp $(BUILD)/prod/mockingboard_pico.uf2 $(DIST)/mockingboard-pico.uf2

clean:
	rm -rf $(DIST)
	rm -rf $(SIM)/build $(SIM)/out.wav $(SIM)/out.mp3

help:
	@sed -n '3,/^$$/p' $(firstword $(MAKEFILE_LIST))

-include Makefile.local
