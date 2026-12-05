# SPDX-License-Identifier: Apache-2.0
#
# usbnic build front-end (CMake does the work).
#
#   make                         every supported app x board  -> out/
#   make APP=probe               one app, all boards it supports
#   make BOARD=rp2350-nologo-usb all apps for one board
#   make APP=probe BOARD=rp2040-zero
#   make list                    supported combinations ("app board")
#   make test                    native unit tests (host compiler)
#   make flash [UF2=file]        flash the attached board (tools/flash.sh)
#   make exp APP=a BOARD=b EXP_TAG=t EXP_DEFS="X=1;Y=2"
#                                experiment image -> out/exp/ (never out/)
#   make clean
#
# Options: PICO_SDK_PATH=/path (override the pico-sdk submodule),
#          GENERATOR="Unix Makefiles" (default: Ninja if installed)

APP       ?=
BOARD     ?=
GENERATOR ?= $(if $(shell command -v ninja 2>/dev/null),Ninja,Unix Makefiles)
CMAKE     ?= cmake

LIST_ARGS := $(if $(APP),-DAPP=$(APP)) $(if $(BOARD),-DBOARD=$(BOARD))
CMAKE_EXTRA := $(if $(PICO_SDK_PATH),-DPICO_SDK_PATH=$(PICO_SDK_PATH))

.PHONY: all list list-json test flash exp clean help check-submodules

all: check-submodules
	@combos="$$($(CMAKE) $(LIST_ARGS) -P cmake/list.cmake)" || exit 1; \
	if [ -z "$$combos" ]; then \
	    echo "no supported combination for APP='$(APP)' BOARD='$(BOARD)' (see make list)" >&2; \
	    $(CMAKE) $(LIST_ARGS) -DVERBOSE=1 -P cmake/list.cmake; exit 1; fi; \
	echo "$$combos" | while read app board; do \
	    echo "=== $$app / $$board"; \
	    $(CMAKE) -S . -B build/$$app-$$board -G "$(GENERATOR)" \
	        -DUSBNIC_APP=$$app -DUSBNIC_BOARD=$$board -DUSBNIC_EXTRA_DEFS= -DUSBNIC_EXP_TAG= -DUSBNIC_VERSION_OVERRIDE=$(USBNIC_VERSION) \
	        $(CMAKE_EXTRA) >build/.cfg-$$app-$$board.log 2>&1 \
	        || { cat build/.cfg-$$app-$$board.log; exit 1; }; \
	    grep "usbnic: app=" build/.cfg-$$app-$$board.log; \
	    $(CMAKE) --build build/$$app-$$board || exit 1; \
	done
	@ls -1 out/*.uf2 2>/dev/null

list:
	@$(CMAKE) $(LIST_ARGS) -P cmake/list.cmake

list-json:
	@$(CMAKE) $(LIST_ARGS) -DFORMAT=json -P cmake/list.cmake

test:
	@$(CMAKE) -S tools/unittest -B build/unittest -G "$(GENERATOR)" >/dev/null
	@$(CMAKE) --build build/unittest
	@cd build/unittest && ctest --output-on-failure

exp: check-submodules
	@[ -n "$(APP)" ] && [ -n "$(BOARD)" ] && [ -n "$(EXP_TAG)" ] && [ -n "$(EXP_DEFS)" ] || \
	    { echo "usage: make exp APP=<app> BOARD=<board> EXP_TAG=<tag> EXP_DEFS='NAME=1;...'" >&2; exit 1; }
	$(CMAKE) -S . -B build/exp-$(EXP_TAG)-$(APP)-$(BOARD) -G "$(GENERATOR)" \
	    -DUSBNIC_APP=$(APP) -DUSBNIC_BOARD=$(BOARD) "-DUSBNIC_EXTRA_DEFS=$(EXP_DEFS)" \
	    -DUSBNIC_EXP_TAG=$(EXP_TAG) -DUSBNIC_VERSION_OVERRIDE= $(CMAKE_EXTRA) >/dev/null
	$(CMAKE) --build build/exp-$(EXP_TAG)-$(APP)-$(BOARD)

# make flash [APP=probe] [BOARD=...] [UF2=file]: software BOOTSEL + copy
flash:
	APP=$(APP) BOARD=$(BOARD) tools/flash.sh $(UF2)

check-submodules:
	@mkdir -p build
	@for d in third_party/pico-sdk third_party/tinyusb third_party/lwip; do \
	    [ -n "$$(ls -A $$d 2>/dev/null)" ] || { echo "$$d is empty: run 'git submodule update --init'" >&2; exit 1; }; \
	done

clean:
	rm -rf build out

help:
	@sed -n '3,16p' Makefile
