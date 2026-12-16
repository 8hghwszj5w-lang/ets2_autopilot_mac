CXX := clang++
SDK := .build/sdk
ARCHIVE := .build/scs_sdk_1_14.zip
SHA := c6c1f7376b7324994d9f9c567f3c4141fbbf305b6bf803bc4cfeef2437b2023a
FLAGS := -std=c++17 -arch x86_64 -mmacosx-version-min=11.0 -Wall -Wextra -Werror -O2 -Isrc -isystem $(SDK)/include
PLUGIN := dist/RoutePilot.dylib
COMMON := src/plugin.cpp src/platform.hpp src/pilot.hpp $(SDK)/.ready
GAME ?= $(HOME)/Library/Application Support/Steam/steamapps/common/Euro Truck Simulator 2
BIN := $(GAME)/Euro Truck Simulator 2.app/Contents/MacOS

.DELETE_ON_ERROR:
.PHONY: all test install package
all: $(PLUGIN)

$(ARCHIVE):
	@mkdir -p .build
	curl -fLsS --retry 2 -o $@ https://download.eurotrucksimulator2.com/scs_sdk_1_14.zip

$(SDK)/.ready: $(ARCHIVE)
	@echo '$(SHA)  $<' | shasum -a 256 -c -
	@unzip -qo $< 'include/*' sdk_license.txt -d $(SDK)
	@touch $@

$(PLUGIN): $(COMMON) src/mac.mm Makefile
	@mkdir -p dist
	$(CXX) $(FLAGS) -dynamiclib -framework AppKit src/plugin.cpp src/mac.mm -o $@ \
		-Wl,-exported_symbol,_scs_input_init,-exported_symbol,_scs_input_shutdown \
		-Wl,-exported_symbol,_scs_telemetry_init,-exported_symbol,_scs_telemetry_shutdown
	@codesign -s - -f $@

.build/test: $(COMMON) tests/test.cpp Makefile
	$(CXX) $(FLAGS) src/plugin.cpp tests/test.cpp -o $@

test: $(PLUGIN) .build/test
	codesign --verify --strict $(PLUGIN)
	.build/test $(PLUGIN)

install: test
	@test -x "$(BIN)/eurotrucks2" || { echo '未找到游戏，请用 GAME 指定游戏目录'; exit 1; }
	@if pgrep -x eurotrucks2 >/dev/null; then echo '请先退出游戏'; exit 1; fi
	mkdir -p "$(BIN)/plugins"
	install -m 755 $(PLUGIN) "$(BIN)/plugins/RoutePilot.dylib"

package: test
	zip -qj dist/RoutePilot-macOS.zip $(PLUGIN) README.md $(SDK)/sdk_license.txt
