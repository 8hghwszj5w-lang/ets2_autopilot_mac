CXX := clang++
SDK := .build/sdk
ARCHIVE := .build/scs_sdk_1_14.zip
SHA := c6c1f7376b7324994d9f9c567f3c4141fbbf305b6bf803bc4cfeef2437b2023a
FLAGS := -std=c++17 -arch x86_64 -mmacosx-version-min=11.0 -Wall -Wextra -Werror -O2 -Isrc -isystem $(SDK)/include
PLUGIN := dist/RoutePilot.dylib
SOURCES := src/plugin.cpp src/map.cpp src/stations.cpp
COMMON := $(SOURCES) src/platform.hpp src/pilot.hpp src/map.hpp src/navigation.hpp src/stations.hpp $(SDK)/.ready
TESTS := tests/test.cpp tests/navigation.cpp tests/stations.cpp
GAME ?= $(HOME)/Library/Application Support/Steam/steamapps/common/Euro Truck Simulator 2
BIN := $(GAME)/Euro Truck Simulator 2.app/Contents/MacOS

.DELETE_ON_ERROR:
.PHONY: all test test-map install package probe
all: $(PLUGIN)

$(ARCHIVE):
	@mkdir -p .build
	curl -fLsS --retry 2 -o $@ https://download.eurotrucksimulator2.com/scs_sdk_1_14.zip

$(SDK)/.ready: $(ARCHIVE)
	@echo '$(SHA)  $<' | shasum -a 256 -c -
	@unzip -qo $< 'include/*' sdk_license.txt -d $(SDK)
	@touch $@

$(PLUGIN): $(COMMON) src/mac.mm src/capture.mm Makefile
	@mkdir -p dist
	$(CXX) $(FLAGS) -DROUTEPILOT_UI -dynamiclib -fobjc-arc -framework AppKit -weak_framework ScreenCaptureKit \
		-framework CoreMedia -framework CoreVideo -lz $(SOURCES) src/mac.mm src/capture.mm -o $@ \
		-Wl,-exported_symbol,_scs_input_init,-exported_symbol,_scs_input_shutdown \
		-Wl,-exported_symbol,_scs_telemetry_init,-exported_symbol,_scs_telemetry_shutdown
	@codesign -s - -f $@

.build/test: $(COMMON) $(TESTS) Makefile
	$(CXX) $(FLAGS) $(SOURCES) $(TESTS) -lz -o $@

.build/probe: src/map.cpp src/map.hpp tests/probe.mm Makefile
	@mkdir -p .build
	$(CXX) $(FLAGS) src/map.cpp tests/probe.mm -framework CoreGraphics -framework ImageIO -framework CoreFoundation -o $@

probe: .build/probe
	.build/probe "$(SHOT)"

test: $(PLUGIN) .build/test
	codesign --verify --strict $(PLUGIN)
	.build/test $(PLUGIN)

test-map: $(PLUGIN) .build/test
	python3 -B tools/index_stations.py --game "$(GAME)" --out .build/test-map.rps
	.build/test $(PLUGIN) .build/test-map.rps

install: test
	@test -x "$(BIN)/eurotrucks2" || { echo '未找到游戏，请用 GAME 指定游戏目录'; exit 1; }
	@if pgrep -x eurotrucks2 >/dev/null; then echo '请先退出游戏'; exit 1; fi
	mkdir -p "$(BIN)/plugins"
	install -m 755 $(PLUGIN) "$(BIN)/plugins/RoutePilot.dylib"

package: test
	zip -qj dist/RoutePilot-macOS.zip $(PLUGIN) README.md tools/index_stations.py $(SDK)/sdk_license.txt
