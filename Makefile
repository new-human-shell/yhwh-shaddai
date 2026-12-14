.DEFAULT_GOAL := build
PYTHON ?= python3
PREFIX ?= $(HOME)/.global
RUNTIME := $(CURDIR)/src/yhwh_shaddai/runtime
BUILD := $(CURDIR)/build

.PHONY: build check install develop uninstall dist clean
build:
	+$(MAKE) -C "$(RUNTIME)/lib/shdi" BUILD="$(BUILD)"

check: build
	YHWH_SHADDAI_NATIVE="$(BUILD)/workspace" SHDI_CHECK_PRESENTATION="$$(dirname "$$(readlink "$(BUILD)/workspace")")" "$(PYTHON)" -m unittest discover -s tests -v

install develop uninstall:
	"$(PYTHON)" tools/install.py "$@" "$(PREFIX)"

dist:
	"$(PYTHON)" -m build

clean:
	rm -rf build dist


.PHONY: db
db: ; @cat -- README.md
