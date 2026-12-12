#!/usr/bin/env bash
# Builds .deb and .rpm packages of the viewer.
#
# Usage: scripts/build_packages.sh [deb|rpm|all]
#
# With no argument, builds every format this machine has the tools for.
# Build the .deb on Debian/Ubuntu: dependency detection needs its package
# database.
#
# Environment:
#   BUILD_DIR   build state (default: <repo>/build-package)
#   OUT_DIR     where the packages are written (default: <repo>/dist)
#   JOBS        parallel build jobs (default: number of CPUs)
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
version_file="$root/VERSION"
[[ -f "$version_file" ]] || { echo "error: missing version file '$version_file'" >&2; exit 1; }
version="$(tr -d '[:space:]' < "$version_file")"
[[ -n "$version" ]] || { echo "error: empty version in '$version_file'" >&2; exit 1; }
app_id="bowsers_image_viewer"
metainfo="io.github.Bowserinator.BowsersImageViewer.metainfo.xml"
build_dir="${BUILD_DIR:-$root/build-package}"
out_dir="${OUT_DIR:-$root/dist}"
jobs="${JOBS:-$(nproc)}"
formats=()
requested=()

for arg in "$@"; do
    case "$arg" in
        deb | rpm) requested+=("$arg") ;;
        all) requested=(deb rpm) ;;
        -h | --help)
            awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "error: unknown argument '$arg'" >&2; exit 1 ;;
    esac
done

require() {
    command -v "$1" >/dev/null || { echo "error: '$1' is required${2:+ ($2)}" >&2; exit 1; }
}

require cmake
require cpack
require readelf

missing_tool() {
    local tool
    case "$1" in
        deb) set -- dpkg-deb dpkg-shlibdeps file ;;
        rpm) set -- rpmbuild rpm2cpio cpio ;;
    esac
    for tool in "$@"; do
        command -v "$tool" >/dev/null || { echo "$tool"; return; }
    done
}

candidates=(deb rpm)
[[ ${#requested[@]} -eq 0 ]] || candidates=("${requested[@]}")
for format in "${candidates[@]}"; do
    missing="$(missing_tool "$format")"
    if [[ -z "$missing" ]]; then
        formats+=("$format")
    elif [[ ${#requested[@]} -gt 0 ]]; then
        echo "error: '$missing' is required to build the .$format" >&2
        exit 1
    else
        echo "Skipping .$format: '$missing' not found"
    fi
done
[[ ${#formats[@]} -gt 0 ]] || { echo "error: no package format can be built here" >&2; exit 1; }

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

extract() {
    local package="$1" dest="$2"
    mkdir -p "$dest"
    case "$package" in
        *.deb) dpkg-deb -x "$package" "$dest" ;;
        *.rpm) (cd "$dest" && rpm2cpio "$package" | cpio -idm --quiet) ;;
    esac
}

verify() {
    local package="$1" tree="$tmp/${1##*/}.tree" size path
    local required=(
        "usr/bin/$app_id"
        "usr/share/applications/$app_id.desktop"
        "usr/share/metainfo/$metainfo"
    )
    for size in 16 24 32 48 64 128 256 512; do
        required+=("usr/share/icons/hicolor/${size}x${size}/apps/$app_id.png")
    done

    extract "$package" "$tree"
    for path in "${required[@]}"; do
        [[ -f "$tree/$path" ]] || { echo "error: $package is missing '$path'" >&2; exit 1; }
    done
    if ! grep -qx "Icon=$app_id" "$tree/usr/share/applications/$app_id.desktop"; then
        echo "error: the desktop entry in $package does not reference icon '$app_id'" >&2
        exit 1
    fi
    if ! grep -q "version=\"$version\"" "$tree/usr/share/metainfo/$metainfo"; then
        echo "error: metainfo in $package does not match version '$version'" >&2
        exit 1
    fi
    case "$package" in
        *.deb)
            local pkg_ver
            pkg_ver="$(dpkg-deb -f "$package" Version)"
            if [[ "$pkg_ver" != "$version" && "$pkg_ver" != "$version-"* ]]; then
                echo "error: $package has version '$pkg_ver', expected '$version'" >&2
                exit 1
            fi
            ;;
        *.rpm)
            if command -v rpm >/dev/null; then
                local pkg_ver
                pkg_ver="$(rpm -qp --qf '%{VERSION}' "$package" 2>/dev/null)"
                if [[ "$pkg_ver" != "$version" ]]; then
                    echo "error: $package has version '$pkg_ver', expected '$version'" >&2
                    exit 1
                fi
            fi
            ;;
    esac
    if readelf -d "$tree/usr/bin/$app_id" | grep -q 'libslint_cpp'; then
        echo "error: $package needs libslint_cpp, which it does not ship" >&2
        exit 1
    fi
    if [[ -e "$tree/usr/include" ]]; then
        echo "error: $package ships development headers" >&2
        exit 1
    fi
    if command -v desktop-file-validate >/dev/null; then
        desktop-file-validate "$tree/usr/share/applications/$app_id.desktop"
    fi
}

cmake -S "$root" -B "$build_dir" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_SHARED_LIBS=OFF
build_log="$build_dir/build.log"
if ! cmake --build "$build_dir" -j "$jobs" 2>&1 | tee "$build_log"; then
    echo "error: the build failed; the full log is in $build_log" >&2
    exit 1
fi

mkdir -p "$out_dir"
for format in "${formats[@]}"; do
    work_dir="$build_dir/cpack-$format"
    rm -rf "$work_dir"
    cpack --config "$build_dir/CPackConfig.cmake" -G "${format^^}" -B "$work_dir" -D CPACK_PACKAGE_VERSION="$version"

    package="$(find "$work_dir" -maxdepth 1 -name "*.$format" -print -quit)"
    [[ -n "$package" ]] || { echo "error: cpack produced no .$format file" >&2; exit 1; }
    verify "$package"
    cp -f "$package" "$out_dir/"
    echo "Built: $out_dir/${package##*/}"
done
