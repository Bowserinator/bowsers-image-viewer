#!/usr/bin/env bash
# Builds a Flatpak bundle of the viewer.
#
# Usage: scripts/build_flatpak.sh [--install]
#
#   --install   also install the result for the current user
#
# Environment:
#   WORK_DIR    build and repository state (default: <repo>/build-flatpak)
#   OUT_DIR     where the .flatpak bundle is written (default: <repo>/dist)
#   BRANCH      Flatpak branch (default: stable)
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
version_file="$root/VERSION"
[[ -f "$version_file" ]] || { echo "error: missing version file '$version_file'" >&2; exit 1; }
version="$(tr -d '[:space:]' < "$version_file")"
[[ -n "$version" ]] || { echo "error: empty version in '$version_file'" >&2; exit 1; }
app_id="io.github.Bowserinator.BowsersImageViewer"
manifest="$root/packaging/flatpak/$app_id.yml"
work_dir="${WORK_DIR:-$root/build-flatpak}"
out_dir="${OUT_DIR:-$root/dist}"
branch="${BRANCH:-stable}"
install_after=false

for arg in "$@"; do
    case "$arg" in
        --install) install_after=true ;;
        -h | --help)
            sed -n '2,11p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *) echo "error: unknown argument '$arg'" >&2; exit 1 ;;
    esac
done

for tool in flatpak flatpak-builder; do
    command -v "$tool" >/dev/null || { echo "error: '$tool' is required" >&2; exit 1; }
done

mkdir -p "$work_dir" "$out_dir"

flatpak-builder \
    --user \
    --force-clean \
    --install-deps-from=flathub \
    --default-branch="$branch" \
    --state-dir="$work_dir/state" \
    --repo="$work_dir/repo" \
    "$work_dir/build" \
    "$manifest"

exports="$work_dir/build/export/share"
if [[ ! -f "$exports/icons/hicolor/512x512/apps/$app_id.png" ]] ||
    [[ ! -f "$exports/metainfo/$app_id.metainfo.xml" ]] ||
    ! grep -qx "Icon=$app_id" "$exports/applications/$app_id.desktop" ||
    ! grep -q "version=\"$version\"" "$exports/metainfo/$app_id.metainfo.xml"; then
    echo "error: the desktop entry, icon or metainfo ($version) was not exported under '$app_id'" >&2
    exit 1
fi

bundle="$out_dir/bowsers_image_viewer-$version.flatpak"
flatpak build-bundle "$work_dir/repo" "$bundle" "$app_id" "$branch"
echo "Built: $bundle"

if $install_after; then
    flatpak install --user -y --reinstall "$bundle"
fi
