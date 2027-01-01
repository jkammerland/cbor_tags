#!/usr/bin/env bash
set -euo pipefail

source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

# The parent leaves compile database generation to the library. Any attempt
# to build a translation unit instead of just analyzing it must fail.
cat > "$work/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(consumer LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)

# Use exactly the dependencies already resolved by the build under test.
foreach(dep IN ITEMS fmt nameof magic_enum doctest clang-tidy.cmake)
  load_cache("${PARENT_BUILD}" READ_WITH_PREFIX parent_ ${dep}_DIR CPM_PACKAGE_${dep}_SOURCE_DIR)
  if(parent_CPM_PACKAGE_${dep}_SOURCE_DIR)
    set(CPM_${dep}_SOURCE "${parent_CPM_PACKAGE_${dep}_SOURCE_DIR}")
  elseif(parent_${dep}_DIR)
    set(${dep}_DIR "${parent_${dep}_DIR}")
  endif()
endforeach()

if(CBOR_TAGS_BUILD_TOOLS)
  set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif()
add_subdirectory("${SOURCE_DIR}" library)
set_property(TARGET cbor_tags_tidy tests PROPERTY CXX_COMPILER_LAUNCHER "${CMAKE_COMMAND};-E;false")
CMAKE

# Record analyzer inputs independently of diagnostics in the selected file.
cat > "$work/probe" <<'PROBE'
#!/usr/bin/env bash
set -euo pipefail
if [[ -n "${GENERATED_HEADER:-}" ]]; then
    grep -Fq 'MAX_REFLECTION_MEMBERS = 32;' "$GENERATED_HEADER"
fi
printf '%s\n' "${!#}" >> "$ANALYZED"
PROBE
chmod +x "$work/probe"

export ANALYZED="$work/analyzed"

check_tidy() {
    local file="$1" tools="$2" target
    local -x GENERATED_HEADER=""
    local -a targets=(tidy)
    if [[ "$tools" == ON ]]; then
        targets+=(tidy-fix)
        GENERATED_HEADER="$work/build/library/tools/include/cbor_tags/cbor_reflection_impl.h"
    fi

    "$cmake" -G Ninja -S "$work" -B "$work/build" -DSOURCE_DIR="$source_dir" \
        -DCPM_PATH="$cpm" -DPARENT_BUILD="$parent_build" -DCPM_SOURCE_CACHE=OFF \
        -DCPM_USE_LOCAL_PACKAGES=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
        -DCBOR_TAGS_BUILD_TESTS=ON -DCBOR_TAGS_BUILD_CLI=OFF \
        -DCBOR_TAGS_BUILD_TOOLS="$tools" -DCBOR_TAGS_REFLECTION_RANGES=1:32 \
        -DCBOR_TAGS_TIDY_TARGET=ON -DCBOR_TAGS_TIDY_TESTS=ON \
        -DCLANG_TIDY_FILE="$source_dir/$file" -DCLANG_TIDY_EXE="$work/probe"

    for target in "${targets[@]}"; do
        # Each analyzer must wait for the requested header on a clean build.
        if [[ -n "$GENERATED_HEADER" ]]; then
            rm -f -- "$GENERATED_HEADER"
        fi
        : > "$ANALYZED"
        "$cmake" --build "$work/build" --target "$target" --parallel 2
        printf '%s\n' "$source_dir/$file" | diff -u - "$ANALYZED"
    done
}

cmake="$1"
cpm="$2"
parent_build="$3"
check_tidy tools/cbor_tags_tidy.cpp OFF
check_tidy test/main.cpp OFF
check_tidy tools/cbor_tags_tidy.cpp ON
check_tidy test/test_header_split_reflection.cpp ON
