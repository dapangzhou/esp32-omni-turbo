.PHONY: all dex cli test test-voice regress install bench clean

ROOT_DIR := $(CURDIR)
DEX_DIST := $(ROOT_DIR)/dist/phone-turbo-server.dex
DEX_EMBED := $(ROOT_DIR)/host-cli/internal/device/phone-turbo-server.dex
CLI_DIST := $(ROOT_DIR)/dist/phone-turbo
INSTALL_BIN := $(HOME)/.local/bin/phone-turbo

all: dex cli

dex:
	@"$(ROOT_DIR)/device-server/build.sh"
	@cp "$(DEX_DIST)" "$(DEX_EMBED)"

cli: dex
	@mkdir -p "$(ROOT_DIR)/dist"
	@cd "$(ROOT_DIR)/host-cli" && go build -ldflags="-s -w" -o "$(CLI_DIST)" ./cmd/phone-turbo
	@ls -lh "$(CLI_DIST)"

test: dex
	@cd "$(ROOT_DIR)/host-cli" && go test -count=1 -v ./...

test-voice:
	@python3 "$(ROOT_DIR)/voice-daemon/test_skills.py"

regress: install
	@python3 "$(ROOT_DIR)/tests/regression.py"

install: cli
	@mkdir -p "$(HOME)/.local/bin"
	@ln -sf "$(CLI_DIST)" "$(INSTALL_BIN)"
	@echo "[OK] 已安装极速单二进制到 $(INSTALL_BIN)"
	@"$(INSTALL_BIN)" version

bench:
	@python3 "$(ROOT_DIR)/tests/benchmark.py"

clean:
	@rm -f "$(CLI_DIST)" "$(DEX_DIST)" "$(DEX_EMBED)"
