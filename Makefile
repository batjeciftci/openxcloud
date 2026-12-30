# OpenXCloud root front door (host checks, incremental CMake/Ninja/CTest, sanitizers, previews).
SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c

CXX ?= clang++
CC_FOR_CXX := $(if $(findstring clang++,$(CXX)),$(subst clang++,clang,$(CXX)),$(if $(findstring g++,$(CXX)),$(subst g++,gcc,$(CXX)),cc))
CXX_TAG := $(shell basename "$(CXX)" | tr -d '\n' | tr -c 'A-Za-z0-9._+-' '_')
JOBS := $(shell nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

HOST_BUILD_DIR := native-app/build/host-tests-$(CXX_TAG)
ASAN_BUILD_DIR := native-app/build/host-asan-$(CXX_TAG)
TSAN_BUILD_DIR := native-app/build/host-tsan-$(CXX_TAG)

SAN_BASE_TARGETS := \
	test_mdns_parser \
	test_castv2_proto \
	test_companion_protocol \
	test_companion_socket_e2e \
	test_input \
	test_android_audio_ring \
	test_media_sink_contract \
	test_application

PYTHON_TESTS := \
	tests/test_ci_routing.py \
	tests/test_diagnostics_cli.py \
	tests/test_e2e_beanjar.py \
	tests/test_e2e_tizen.py \
	tests/test_e2e_android.py \
	tests/test_preview_packaging.py \
	tests/test_tizen_packaging.py \
	tests/test_android_packaging.py \
	tests/test_release_tools.py \
	tests/test_cast_receiver_e2e.py

.PHONY: help doctor boundaries test check test-san preview

help:
	@printf '%s\n' \
		'Targets:' \
		'  make doctor      Verify host toolchain versions and third_party/install-host readiness' \
		'  make boundaries  Run core boundary guard and mechanical hygiene gate' \
		'  make test        Incremental CMake/Ninja/CTest host C++ suites (CXX=$(CXX))' \
		'  make check       boundaries + test + Python unit/packaging/Cast E2E checks' \
		'  make test-san    Incremental ASan+UBSan and TSan runs of concurrency/protocol suites' \
		'  make preview     Render deterministic 1080p and 720p UI previews'

doctor:
	@fail=0; \
	check_req() { \
		if command -v "$$1" >/dev/null 2>&1; then \
			ver=$$( "$$1" --version 2>&1 | head -n 1 ); \
			printf '  [ok]   %-10s %s\n' "$$1" "$$ver"; \
		else \
			printf '  [FAIL] %-10s missing\n' "$$1" >&2; \
			fail=1; \
		fi; \
	}; \
	check_opt() { \
		if command -v "$$1" >/dev/null 2>&1; then \
			ver=$$( "$$1" --version 2>&1 | head -n 1 ); \
			printf '  [ok]   %-10s %s\n' "$$1" "$$ver"; \
		else \
			printf '  [opt]  %-10s not installed (optional)\n' "$$1"; \
		fi; \
	}; \
	echo "== Host toolchain"; \
	check_req cmake; \
	check_req ninja; \
	check_req clang++; \
	check_req g++; \
	check_req python3; \
	check_opt podman; \
	check_opt ccache; \
	echo "== Host libraries & third_party/install-host"; \
	if pkg-config --exists opus libcurl openssl sdl2; then \
		printf '  [ok]   pkg-config opus=%s libcurl=%s openssl=%s sdl2=%s\n' \
			"$$(pkg-config --modversion opus)" \
			"$$(pkg-config --modversion libcurl)" \
			"$$(pkg-config --modversion openssl)" \
			"$$(pkg-config --modversion sdl2)"; \
	else \
		printf '  [FAIL] pkg-config missing one of: opus libcurl openssl sdl2\n' >&2; \
		fail=1; \
	fi; \
	want_sha=$$(cd native-app/patches && sha256sum -- *.patch | LC_ALL=C sort | sha256sum | cut -d' ' -f1); \
	have_sha=$$(cat native-app/third_party/install-host/.xc-common-patches-sha 2>/dev/null || true); \
	if [[ -f native-app/third_party/install-host/lib/libdatachannel.a ]] && \
	   grep -q 'iceRtt(' native-app/third_party/install-host/include/rtc/peerconnection.hpp 2>/dev/null && \
	   [[ "$$have_sha" == "$$want_sha" ]]; then \
		printf '  [ok]   install-host libdatachannel patched (sha=%s)\n' "$${have_sha:0:12}"; \
	else \
		printf '  [FAIL] native-app/third_party/install-host missing or stale (run: cd native-app && tools/build-deps.sh host)\n' >&2; \
		fail=1; \
	fi; \
	exit $$fail

boundaries:
	native-app/tools/check-core-boundaries.sh native-app
	native-app/tools/check-hygiene.sh

test:
	@need_cfg=0; \
	if [[ ! -f "$(HOST_BUILD_DIR)/build.ninja" || ! -f "$(HOST_BUILD_DIR)/CMakeCache.txt" ]]; then \
		need_cfg=1; \
	elif [[ -f native-app/third_party/install-host/lib/libdatachannel.a ]] && \
	     grep -q '^XC_HAVE_LIBDATACHANNEL:INTERNAL=OFF$$' "$(HOST_BUILD_DIR)/CMakeCache.txt" 2>/dev/null; then \
		need_cfg=1; \
	fi; \
	if [[ $$need_cfg == 1 ]]; then \
		cmake -S . -B "$(HOST_BUILD_DIR)" -G Ninja \
			-DCMAKE_C_FLAGS="-O1 -g" \
			-DCMAKE_CXX_FLAGS="-O1 -g" \
			-DCMAKE_C_COMPILER="$(CC_FOR_CXX)" \
			-DCMAKE_CXX_COMPILER="$(CXX)" \
			-DXC_TARGET_PLATFORM=host \
			-DXC_BUILD_HOST_TESTS=ON \
			-DXC_WERROR=ON; \
	elif ! grep -q '^XC_WERROR:BOOL=ON$$' "$(HOST_BUILD_DIR)/CMakeCache.txt" 2>/dev/null; then \
		cmake -B "$(HOST_BUILD_DIR)" -DXC_WERROR=ON; \
	fi
	cmake --build "$(HOST_BUILD_DIR)" -j"$(JOBS)"
	ctest --test-dir "$(HOST_BUILD_DIR)" --output-on-failure -j"$(JOBS)"

check: boundaries test
	@cd native-app && for t in $(PYTHON_TESTS); do \
		echo "== $$t"; \
		python3 "$$t"; \
	done

test-san:
	@san_targets="$(SAN_BASE_TARGETS)"; \
	if [[ -f native-app/third_party/install-host/lib/libdatachannel.a ]]; then \
		san_targets="$$san_targets test_google_cast_service"; \
	fi; \
	san_regex="^$$(printf '%s\n' $$san_targets | paste -sd'|' -)$$"; \
	echo "== ASan + UBSan ($(CXX))"; \
	if [[ ! -f "$(ASAN_BUILD_DIR)/build.ninja" ]]; then \
		cmake -S . -B "$(ASAN_BUILD_DIR)" -G Ninja \
			-DCMAKE_C_COMPILER="$(CC_FOR_CXX)" \
			-DCMAKE_CXX_COMPILER="$(CXX)" \
			-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g" \
			-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g" \
			-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" \
			-DXC_TARGET_PLATFORM=host \
			-DXC_BUILD_HOST_TESTS=ON \
			-DXC_WERROR=ON; \
	fi; \
	cmake --build "$(ASAN_BUILD_DIR)" --target $$san_targets -j"$(JOBS)"; \
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
	UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
		ctest --test-dir "$(ASAN_BUILD_DIR)" --output-on-failure -R "$$san_regex" -j"$(JOBS)"; \
	echo "== TSan ($(CXX))"; \
	if [[ ! -f "$(TSAN_BUILD_DIR)/build.ninja" ]]; then \
		cmake -S . -B "$(TSAN_BUILD_DIR)" -G Ninja \
			-DCMAKE_C_COMPILER="$(CC_FOR_CXX)" \
			-DCMAKE_CXX_COMPILER="$(CXX)" \
			-DCMAKE_C_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -O1 -g" \
			-DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer -O1 -g" \
			-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" \
			-DXC_TARGET_PLATFORM=host \
			-DXC_BUILD_HOST_TESTS=ON \
			-DXC_WERROR=ON; \
	fi; \
	cmake --build "$(TSAN_BUILD_DIR)" --target $$san_targets -j"$(JOBS)"; \
	TSAN_OPTIONS=halt_on_error=1:suppressions=$(CURDIR)/native-app/tests/tsan.supp \
		ctest --test-dir "$(TSAN_BUILD_DIR)" --output-on-failure -R "$$san_regex" -j"$(JOBS)"

preview:
	cd native-app && CXX="$(CXX)" tools/render-ui-preview.sh
