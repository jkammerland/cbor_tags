#!/usr/bin/env bash
set -euo pipefail

# Run against each full installation, including the release helper's exports.
source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
prefix="$1"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

check_components() {
    local name="$1" expect_tags="$2"
    shift 2
    cmake -S "$source_dir/test/consumer/components" -B "$work/$name" \
        -Dcbor_tags_DIR="$prefix/share/cmake/cbor_tags" -DEXPECT_TAGS="$expect_tags" "$@"
}

check_components installed ON
check_components missing-fmt OFF -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON
check_components missing-nameof OFF -DCMAKE_DISABLE_FIND_PACKAGE_nameof=ON
check_components old-fmt OFF -DTEST_fmt_VERSION=11.0.1
check_components old-nameof OFF -DTEST_nameof_VERSION=0.10.3
check_components minimum ON -DTEST_fmt_VERSION=11.0.2 -DTEST_nameof_VERSION=0.10.4
check_components newer ON -DTEST_fmt_VERSION=12.0.0 -DTEST_nameof_VERSION=1.0.0
