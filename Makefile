PRESET ?= release
BUILD_DIR := build/$(PRESET)
CMAKE ?= cmake
CLANG_FORMAT ?= clang-format
CLANG_TIDY ?= clang-tidy
SRC_FILES := $(shell find src -type f \( -name '*.hpp' -o -name '*.cpp' \) | sort)

.PHONY: configure build format format-check lint test check clean

configure:
	$(CMAKE) --preset $(PRESET)

build: configure
	$(CMAKE) --build --preset $(PRESET)

format:
	$(CLANG_FORMAT) -i $(SRC_FILES)

format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(SRC_FILES)

lint: configure
	$(CLANG_TIDY) -p "$(BUILD_DIR)" $(SRC_FILES)

test: build
	ctest --test-dir "$(BUILD_DIR)" --output-on-failure

check: build format-check lint test

clean:
	rm -rf build
