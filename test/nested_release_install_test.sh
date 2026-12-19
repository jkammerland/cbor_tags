#!/usr/bin/env bash
set -euo pipefail

# Use installed dependencies. Pass -DCBOR_TAGS_OFFLINE=ON when the pinned
# release helper is also installed on CMAKE_PREFIX_PATH.
source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

cat > "$work/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(parent LANGUAGES CXX)
add_subdirectory("${CBOR_TAGS_SOURCE_DIR}" library)
CMAKE

cmake -S "$work" -B "$work/build" -DCBOR_TAGS_SOURCE_DIR="$source_dir" \
    -DCBOR_TAGS_INSTALL=ON -DCBOR_TAGS_ENABLE_CPACK=ON "$@"
cmake --install "$work/build" --prefix "$work/prefix"

# The consumer must find the dependencies even after leaving the library scope.
cmake -S "$source_dir/test_package" -B "$work/consumer" \
    -DCMAKE_CXX_STANDARD=20 -DCMAKE_PREFIX_PATH="$work/prefix"
cmake --build "$work/consumer"
"$work/consumer/test_package"
bash "$source_dir/test/package_components_test.sh" "$work/prefix"
