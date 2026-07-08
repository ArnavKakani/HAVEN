# ============================================================================
#  HAVEN — convenience wrapper.  Run `make` (or `make help`) for the list.
# ============================================================================
PIO       ?= pio
PY        ?= python3
HAVEN_PSK ?= HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!

.PHONY: help build node beacon repeater \
        flash-node flash-beacon flash-repeater monitor \
        host web web-docker web-docker-cloud clean

help:
	@echo "HAVEN make targets:"
	@echo "  Firmware (PlatformIO):"
	@echo "    make build            build all 3 firmwares (no board needed)"
	@echo "    make node             build+flash+monitor the WATCH (XIAO C3)"
	@echo "    make beacon           build+flash+monitor a BEACON (ESP32)"
	@echo "    make repeater         build+flash+monitor a REPEATER (ESP32)"
	@echo "    make flash-node       flash the watch without opening the monitor"
	@echo "  Laptop host tool:"
	@echo "    make host             venv + run haven_host.py (BLE)"
	@echo "  Web AI assistant:"
	@echo "    make web              venv + run server.py (free Ollama default)"
	@echo "    make web-docker       Docker: web + local Ollama, one command"
	@echo "    make web-docker-cloud Docker: web against a cloud LLM (web/.env)"
	@echo "  make clean              remove build artifacts and venvs"

# ---- Firmware --------------------------------------------------------------
build:
	$(PIO) run -e node -e beacon -e repeater

node beacon repeater:
	$(PIO) run -e $@ -t upload && $(PIO) device monitor -e $@

flash-node:
	$(PIO) run -e node -t upload
flash-beacon:
	$(PIO) run -e beacon -t upload
flash-repeater:
	$(PIO) run -e repeater -t upload

# ---- Laptop host tool ------------------------------------------------------
host:
	cd host && $(PY) -m venv .venv && . .venv/bin/activate && \
		pip install -q -r requirements.txt && $(PY) haven_host.py ble

# ---- Web AI assistant ------------------------------------------------------
web:
	cd web && $(PY) -m venv .venv && . .venv/bin/activate && \
		pip install -q -r requirements.txt && \
		HAVEN_PSK="$(HAVEN_PSK)" $(PY) server.py

web-docker:
	cd web && docker compose --profile local up --build

web-docker-cloud:
	cd web && docker compose up --build

# ---- Cleanup ---------------------------------------------------------------
clean:
	-$(PIO) run -t clean
	rm -rf web/.venv host/.venv web/__pycache__ host/__pycache__
