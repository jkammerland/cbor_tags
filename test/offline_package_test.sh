#!/usr/bin/env bash
set -euo pipefail

# Run in a network namespace against an extracted source archive. CMAKE_PREFIX_PATH
# supplies the installed dependencies, independently of any package manager.
source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

export HOME="$work/home"
mkdir "$HOME"

# Default source consumers with installed packages also avoid bootstrapping CPM.
cmake -S "$source_dir/test/consumer/source_archive" -B "$work/source" \
    -DCBOR_TAGS_SOURCE_DIR="$source_dir"
cmake --build "$work/source"
ctest --test-dir "$work/source" --output-on-failure --no-tests=error

# Installing the CLI exercises the tools subdirectory as well as the library.
cmake -S "$source_dir" -B "$work/build" -DCBOR_TAGS_OFFLINE=ON \
    -DCBOR_TAGS_BUILD_CLI=ON -DCBOR_TAGS_INSTALL=ON
cmake --build "$work/build"
cmake --install "$work/build" --prefix "$work/prefix"

cmake -S "$source_dir/test_package" -B "$work/consumer" \
    -DCMAKE_CXX_STANDARD=20 -DCMAKE_PREFIX_PATH="$work/prefix"
cmake --build "$work/consumer"
"$work/consumer/test_package"
bash "$source_dir/test/package_components_test.sh" "$work/prefix"

# Disable packages explicitly so missing-dependency failures are host-independent.
expect_configure_failure() {
    local name="$1" diagnostic="$2"
    shift 2

    if cmake -S "$source_dir" -B "$work/$name" -DCBOR_TAGS_OFFLINE=ON "$@" >"$work/$name.log" 2>&1; then
        echo "Unexpected configure success for $name" >&2
        exit 1
    fi
    if ! grep -Fq -- "$diagnostic" "$work/$name.log"; then
        cat "$work/$name.log" >&2
        exit 1
    fi
}

expect_configure_failure missing-fmt 'find_package for module fmt' -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON
expect_configure_failure missing-nameof 'find_package for module nameof' -DCMAKE_DISABLE_FIND_PACKAGE_nameof=ON
expect_configure_failure missing-magic 'find_package for module magic_enum' \
    -DCBOR_TAGS_USE_MAGIC_ENUM_NAMES=ON -DCMAKE_DISABLE_FIND_PACKAGE_magic_enum=ON
expect_configure_failure missing-openssl 'find_package for module OpenSSL' \
    -DCBOR_TAGS_ENABLE_CWT_OPENSSL=ON -DCMAKE_DISABLE_FIND_PACKAGE_OpenSSL=ON
expect_configure_failure development 'CBOR_TAGS_OFFLINE cannot download' -DCBOR_TAGS_BUILD_TESTS=ON

expect_configure_failure debug-needs-fmt 'find_package for module fmt' \
    -DCBOR_TAGS_CORE_ONLY=ON -DCBOR_TAGS_DEBUG=ON -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON
expect_configure_failure core-cli 'require CBOR_TAGS_CORE_ONLY=OFF' \
    -DCBOR_TAGS_CORE_ONLY=ON -DCBOR_TAGS_BUILD_CLI=ON

# Neither producing nor consuming the default C++20 core needs fmt or nameof.
cmake -S "$source_dir" -B "$work/core" -DCBOR_TAGS_OFFLINE=ON \
    -DCBOR_TAGS_CORE_ONLY=ON -DCBOR_TAGS_INSTALL=ON \
    -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON -DCMAKE_DISABLE_FIND_PACKAGE_nameof=ON
cmake --build "$work/core"
cmake --install "$work/core" --prefix "$work/core-prefix"

# Consume both installations from clean projects and compile the core headers once.
consume_core() {
    local prefix="$1" check_headers="$2"
    cmake -S "$source_dir/test/consumer/core" -B "$work/$prefix-consumer" \
        -DCMAKE_PREFIX_PATH="$work/$prefix" -DCHECK_PUBLIC_HEADERS="$check_headers"
    cmake --build "$work/$prefix-consumer"
    "$work/$prefix-consumer/core_consumer"
}

consume_core core-prefix ON
consume_core prefix OFF
