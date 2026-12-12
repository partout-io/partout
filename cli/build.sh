#!/usr/bin/env bash
set -euo pipefail

configuration=${1:-Release}
if [[ $# -gt 1 ]]; then
    echo "Usage: $0 [Debug|Release|RelWithDebInfo|MinSizeRel]" >&2
    exit 1
fi
case "$configuration" in
    Debug|Release|RelWithDebInfo|MinSizeRel) ;;
    *)
        echo "Invalid configuration: $configuration" >&2
        exit 1
        ;;
esac

script_directory=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
build_directory="$script_directory/build"
output_directory="$script_directory/out"

cmake -S "$script_directory" -B "$build_directory" -DCMAKE_BUILD_TYPE="$configuration"
cmake --build "$build_directory" --config "$configuration" --target partout-cli --parallel
install_args=(--install "$build_directory" --config "$configuration" --prefix "$output_directory")
if [[ $configuration == Release || $configuration == MinSizeRel ]]; then
    install_args+=(--strip)
fi
cmake "${install_args[@]}"
