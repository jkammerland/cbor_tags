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

add_subdirectory("${SOURCE_DIR}" library)
set_property(TARGET cbor_tags_tidy tests PROPERTY CXX_COMPILER_LAUNCHER "${CMAKE_COMMAND};-E;false")
CMAKE

# Record analyzer inputs independently of diagnostics in the selected file.
cat > "$work/probe" <<'PROBE'
#!/usr/bin/env bash
set -euo pipefail
printf '%s\n' "${!#}" >> "$ANALYZED"
PROBE
chmod +x "$work/probe"

export ANALYZED="$work/analyzed"
for file in tools/cbor_tags_tidy.cpp test/main.cpp; do
    : > "$ANALYZED"
    "$1" -G Ninja -S "$work" -B "$work/build" -DSOURCE_DIR="$source_dir" \
        -DCPM_PATH="$2" -DPARENT_BUILD="$3" -DCPM_SOURCE_CACHE=OFF \
        -DCPM_USE_LOCAL_PACKAGES=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
        -DCBOR_TAGS_BUILD_TESTS=ON -DCBOR_TAGS_BUILD_CLI=OFF \
        -DCBOR_TAGS_TIDY_TARGET=ON -DCBOR_TAGS_TIDY_TESTS=ON \
        -DCLANG_TIDY_FILE="$source_dir/$file" -DCLANG_TIDY_EXE="$work/probe"
    "$1" --build "$work/build" --target tidy --parallel 2
    printf '%s\n' "$source_dir/$file" | diff -u - "$ANALYZED"
done
