.PHONY: all dex cli test test-voice regress install bench clean mhxy-setup mhxy-test mhxy-run mhxy-serve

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

MHXY_PY := $(ROOT_DIR)/tools/mhxy/.venv/bin/python
MHXY_HOST ?= 127.0.0.1

mhxy-setup:
	@~/.local/bin/uv venv --python 3.13 "$(ROOT_DIR)/tools/mhxy/.venv" 2>/dev/null || true
	@~/.local/bin/uv pip install --python "$(MHXY_PY)" -r "$(ROOT_DIR)/tools/mhxy/requirements.txt"
	@test -d "$(ROOT_DIR)/third_party/Maa_MHXY_MG/.git" || git clone --depth 1 https://github.com/gitlihang/Maa_MHXY_MG.git "$(ROOT_DIR)/third_party/Maa_MHXY_MG"
	@echo "[OK] mhxy 环境就绪（MaaFw + Maa_MHXY_MG）"

mhxy-test:
	@"$(MHXY_PY)" -m unittest discover -s tools/mhxy/tests -t . -v

mhxy-run:
	@"$(MHXY_PY)" -m tools.mhxy.runner run "$(TASK)" $(ARGS)

mhxy-serve:
	@"$(MHXY_PY)" -m tools.mhxy.runner serve --host $(MHXY_HOST) --port 19850
