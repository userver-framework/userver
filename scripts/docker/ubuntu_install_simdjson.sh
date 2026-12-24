#!/bin/bash
set -euo pipefail

version=5.4.1
sha256=69441a278d01f834d3af21b6298ed7943afebfd04053b3830d584b2c4149f646
work_dir=$(mktemp -d)
trap 'rm -rf "$work_dir"' EXIT

if [[ $# != 0 && ( $# != 2 || $1 != --download-only ) ]]; then
    echo "Usage: $0 [--download-only ARCHIVE]" >&2
    exit 2
fi

archive="$work_dir/simdjson.tar.gz"
curl -fsSL "https://github.com/simdjson/simdjson/archive/v${version}.tar.gz" -o "$archive"
echo "$sha256  $archive" | sha256sum -c -
if [[ $# == 2 ]]; then
    mv "$archive" "$2"
    exit 0
fi

tar -xzf "$archive" -C "$work_dir"
cmake -S "$work_dir/simdjson-$version" -B "$work_dir/build" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF
cmake --build "$work_dir/build"
cmake --install "$work_dir/build"
