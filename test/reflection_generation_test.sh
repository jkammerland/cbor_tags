#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
work="$(mktemp -d)"
trap 'chmod -R u+w "$work"; rm -rf -- "$work"' EXIT

# Use a read-only copy so an erroneous generator never alters the checkout.
mkdir "$work/source"
cd "$repo_root"
cp -R CMakeLists.txt cbor_tags_config.h.in cmake include tools LICENSE "$work/source/"
chmod -R a-w "$work/source"
header=include/cbor_tags/cbor_reflection_impl.h

# Compile the same consumer against the build target and the installed package.
cat >"$work/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.25)
project(reflection_consumer)
if(USE_INSTALLED)
  find_package(cbor_tags REQUIRED CONFIG)
else()
  add_subdirectory(source)
endif()
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE cbor::tags)
target_compile_definitions(consumer PRIVATE EXPECTED_LIMIT=${EXPECTED_LIMIT})
CMAKE

cat >"$work/main.cpp" <<'CPP'
#include <cbor_tags/cbor_reflection.h>
#include <tuple>
#include <type_traits>

static_assert(cbor::tags::detail::MAX_REFLECTION_MEMBERS == EXPECTED_LIMIT);

#if EXPECTED_LIMIT == 32
struct record {
    int a, b, c, d, e, f, g, h;
    int i, j, k, l, m, n, o, p;
    int q, r, s, t, u, v, w, x;
    int y, z, aa, ab, ac, ad, ae, af;
};

using fields = decltype(cbor::tags::to_tuple(record{}));
static_assert(std::tuple_size_v<fields> == 32);
static_assert(std::is_same_v<std::tuple_element_t<31, fields>, int>);
#endif

int main() {}
CPP

# Reconfigure with a new limit, then configure another build before regenerating.
custom="$work/custom"
default="$work/default"
cmake -S "$work" -B "$custom" "$@" -DCBOR_TAGS_INSTALL=ON -DCBOR_TAGS_BUILD_TOOLS=ON \
    -DCBOR_TAGS_REFLECTION_RANGES=1:24 -DEXPECTED_LIMIT=24
cmake --build "$custom" --target consumer
cmake -S "$work" -B "$custom" -DCBOR_TAGS_REFLECTION_RANGES=1:32 -DEXPECTED_LIMIT=32
cmake -S "$work" -B "$default" "$@" -DCBOR_TAGS_BUILD_TOOLS=OFF -DEXPECTED_LIMIT=24
cmake --build "$custom" --target consumer
cmake --build "$default" --target consumer

# Cleaning and regenerating must leave the default build usable.
cmake --build "$custom" --target clean
cmp "$work/source/$header" "$repo_root/$header"
cmake --build "$custom" --target run_reflection_module_generator
# Check the manual target before the consumer could regenerate the file.
cmake --install "$custom" --prefix "$work/component" --component headers
cmake --build "$custom" --target consumer
cmake --install "$custom" --prefix "$work/prefix"
cmp "$work/prefix/$header" "$work/component/$header"
cmake -S "$work" -B "$work/installed" -DUSE_INSTALLED=ON -DEXPECTED_LIMIT=32 -DCMAKE_PREFIX_PATH="$work/prefix"
cmake --build "$work/installed" --target consumer

# A tools-off reconfigure must not pick up a stale generated header.
cmake -S "$work" -B "$custom" -DCBOR_TAGS_BUILD_TOOLS=OFF -DEXPECTED_LIMIT=24
cmake --build "$custom" --target consumer
cmake --install "$custom" --prefix "$work/default-prefix"
cmp "$work/default-prefix/$header" "$repo_root/$header"
cmp "$work/source/$header" "$repo_root/$header"
