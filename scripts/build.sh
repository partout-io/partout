#!/bin/bash
set -e
build_dir=.cmake
bin_dir=bin
crypto_selected=
crypto_openssl=
crypto_mbedtls=
script_dir="$(dirname "$0")"

print_common_help() {
    cat "$script_dir/build-help.txt"
}

print_help() {
    cat <<EOF
Usage: scripts/build.sh [options]

Options:
EOF
    print_common_help
    cat <<EOF
  -gen-models [all|swift|kotlin|cpp]
                                 Generate OpenAPI models with Zig
  --update-golden                Update golden hashes with -gen-models
  -config Debug|Release|RelWithDebInfo|MinSizeRel
                                 Set the CMake build type
EOF
}

for arg in "$@"; do
    if [[ $arg == -h || $arg == --help ]]; then
        print_help
        exit 0
    fi
done

root_dir="$script_dir"/..
pushd $root_dir

generate_model_files() {
    if [[ $update_golden == 1 ]]; then
        set -- "$@" --update-golden tests/codegen/golden.json
    fi
    scripts/gen-models.sh "$@"
}

generate_swift_models() {
    local openapi=$1

    generate_model_files "$openapi" swift runtimes/apple/Sources/PartoutCore/OpenAPI/Codegen PartoutCore
}

generate_kotlin_models() {
    local openapi=$1
    local package=io.partout.models
    local models=runtimes
    local tmpmodels=runtimes-models

    generate_model_files "$openapi" kotlin "$tmpmodels" "$package"
    rm -rf $models/android/src/io/partout/models
    mv $tmpmodels/src/main/kotlin/io/partout/models $models/android/src/io/partout
    rm -rf $tmpmodels
}

generate_cpp_models() {
    local openapi=$1

    generate_model_files "$openapi" cpp runtimes/cpp Partout.Models
}

generate_models() {
    local language=${1:-all}
    local openapi=scripts/openapi.yaml

    case $language in
        all)
            generate_swift_models $openapi
            generate_kotlin_models $openapi
            generate_cpp_models $openapi
            ;;
        swift)
            generate_swift_models $openapi
            ;;
        kotlin)
            generate_kotlin_models $openapi
            ;;
        cpp)
            generate_cpp_models $openapi
            ;;
        *)
            echo "Unknown models language '$language'; expected 'all', 'swift', 'kotlin', or 'cpp'"
            exit 1
            ;;
    esac
}

positional_args=()
cmake_opts=()
if [[ $# -eq 0 ]]; then
    do_build=1
fi
while [[ $# -gt 0 ]]; do
    case $1 in
        -clean)
            rm -rf $build_dir $bin_dir
            shift
            ;;
        -gen)
            do_build=1
            gen_build=1
            shift
            ;;
        -gen-models)
            gen_models=1
            if [[ -n $2 && $2 != -* ]]; then
                gen_models_language=$2
                shift
            fi
            shift
            ;;
        --update-golden)
            update_golden=1
            shift
            ;;
        -config)
            cmake_opts+=("-DCMAKE_BUILD_TYPE=$2")
            shift
            shift
            ;;
        -install)
            if [[ -z ${2:-} || $2 == -* ]]; then
                echo "-install requires a value"
                exit 1
            fi
            install_dir=$2
            mkdir -p "$install_dir"
            cmake_opts+=("-DCMAKE_INSTALL_PREFIX=$install_dir")
            do_build=1
            shift
            shift
            ;;
        -crypto)
            # openssl|mbedtls, comma-separated
            if [[ -z ${2:-} || $2 == -* ]]; then
                echo "-crypto requires a value"
                exit 1
            fi
            if [[ $2 == ,* || $2 == *, || $2 == *,,* ]]; then
                echo "Empty crypto in '$2'"
                exit 1
            fi
            crypto_selected=1
            do_build=1
            IFS=',' read -ra crypto_args <<< "$2"
            for crypto in "${crypto_args[@]}"; do
                crypto="${crypto//[[:space:]]/}"
                case $crypto in
                    openssl)
                        crypto_openssl=1
                        ;;
                    mbedtls)
                        crypto_mbedtls=1
                        ;;
                    "")
                        echo "Empty crypto in '$2'"
                        exit 1
                        ;;
                    *)
                        echo "Unknown crypto '$crypto'"
                        exit 1
                        ;;
                esac
            done
            shift
            shift
            ;;
        -openvpn)
            do_build=1
            cmake_opts+=("-DPP_BUILD_USE_OPENVPN=ON")
            shift
            ;;
        -wireguard)
            do_build=1
            cmake_opts+=("-DPP_BUILD_USE_WIREGUARD=ON")
            shift
            ;;
        -android)
            is_android=1
            build_dir=.cmake-android
            cmake_opts+=("-DCMAKE_TOOLCHAIN_FILE=${ANDROID_NDK_HOME}/build/cmake/android.toolchain.cmake")
            cmake_opts+=("-DANDROID_PLATFORM=android-24")
            cmake_opts+=("-DANDROID_ABI=arm64-v8a")
            shift
            ;;
        -prebuilts)
            if [[ -z ${2:-} || $2 == -* ]]; then
                echo "-prebuilts requires a version"
                exit 1
            fi
            prebuilts_url="https://github.com/partout-io/prebuilts/releases/download/$2"
            cmake_opts+=("-DPP_BUILD_VENDOR_PREBUILT_URL=$prebuilts_url")
            shift
            shift
            ;;
        -*|--*)
            echo "Unknown option $1"
            exit 1
            ;;
        *)
            positional_args+=("$1")
            shift
            ;;
    esac
done
set -- "${positional_args[@]}"
if [[ $update_golden == 1 && $gen_models != 1 ]]; then
    echo "--update-golden requires -gen-models" >&2
    exit 1
fi

# Crypto
if [[ $crypto_selected == 1 ]]; then
    if [[ $crypto_openssl == 1 ]]; then
        cmake_opts+=("-DPP_BUILD_USE_OPENSSL=ON")
    else
        cmake_opts+=("-DPP_BUILD_USE_OPENSSL=OFF")
    fi
    if [[ $crypto_mbedtls == 1 ]]; then
        cmake_opts+=("-DPP_BUILD_USE_MBEDTLS=ON")
    else
        cmake_opts+=("-DPP_BUILD_USE_MBEDTLS=OFF")
    fi
fi

# Generate models
if [[ $gen_models == 1 ]]; then
    generate_models $gen_models_language
fi

# Configure CMake
if [[ $gen_build == 1 ]]; then
    mkdir -p $build_dir
    cmake -G Ninja -S . -B $build_dir "${cmake_opts[@]}"
elif [[ $do_build == 1 && ! -f $build_dir/CMakeCache.txt ]]; then
    echo "Build directory is not configured; run scripts/build.sh -gen first"
    exit 1
fi

# Execute
if [[ $do_build == 1 ]]; then
    cmake --build $build_dir
fi
if [[ -n $install_dir ]]; then
    install_args=(--install "$build_dir")
    # A rebuild can reuse the configuration without passing -config again.
    if grep -Eiq '^CMAKE_BUILD_TYPE:[^=]+=(Release|MinSizeRel)$' "$build_dir/CMakeCache.txt"; then
        install_args+=(--strip)
    fi
    cmake "${install_args[@]}"
fi

popd
