#!/usr/bin/env bash
# Bundles a built VCDPlayer.exe (MSYS2 mingw/clang build) into a
# self-contained, portable folder: every non-system DLL it depends on
# (transitively) plus the Qt platform plugin, since neither ships in a
# default Windows install. Must run inside the MSYS2 shell that built the
# exe (relies on $MSYSTEM_PREFIX and its `objdump`).
set -euo pipefail

exe="$1"       # path to the built executable, e.g. build/VCDPlayer.exe
out_name="$2"  # archive/folder base name, e.g. VCDPlayer-windows-x64-portable

prefix="${MSYSTEM_PREFIX:?run this inside an MSYS2 shell (MSYSTEM_PREFIX unset)}"
dist_dir="dist/${out_name}"

rm -rf dist
mkdir -p "$dist_dir"
cp "$exe" "$dist_dir/"

# Bundled GLSL user shaders (see shaders/README.md): CMake copies them next
# to the built exe, so they're already sitting right beside it here too.
shaders_dir="$(dirname "$exe")/shaders"
[ -d "$shaders_dir" ] && cp -r "$shaders_dir" "$dist_dir/"

# Qt loads its plugins at runtime, so they're not among the .exe's imports.
# Without the platform one it can't create a window at all ("no Qt platform
# plugin could be initialized"); without the style one, which has changed name
# in Qt 6.7, it falls back to the looks of Windows 95.
bundle_plugin() {  # folder, then the names it may have
  local folder="$1" name plugin
  shift
  for name in "$@"; do
    plugin="$(find "$prefix" -ipath "*/plugins/$folder/$name" -print -quit)"
    [ -n "$plugin" ] || continue
    mkdir -p "$dist_dir/$folder"
    cp "$plugin" "$dist_dir/$folder/"
    queue+=("$dist_dir/$folder/$name")
    return
  done
  echo "no $folder/{$*} under $prefix" >&2
  exit 1
}

# Deliberately not `ldd`: MSYS2's ldd resolves a native (non-MSYS) PE
# executable's imports by actually running it, which for a Qt6 GUI app
# means it launches the app and blocks on its event loop instead of
# returning. `objdump -p` reads the PE import table statically instead.
direct_deps() {
  objdump -p "$1" 2>/dev/null | awk '/DLL Name:/ { print $3 }'
}

declare -A seen
queue=("$dist_dir/$(basename "$exe")")
bundle_plugin platforms qwindows.dll
bundle_plugin styles qmodernwindowsstyle.dll qwindowsvistastyle.dll
while [ "${#queue[@]}" -gt 0 ]; do
  bin="${queue[0]}"
  queue=("${queue[@]:1}")
  for name in $(direct_deps "$bin"); do
    src="$prefix/bin/$name"
    [ -f "$src" ] || continue  # a Windows/system DLL, not ours to bundle
    if [ -z "${seen[$name]+x}" ]; then
      seen[$name]=1
      cp -n "$src" "$dist_dir/"
      queue+=("$dist_dir/$name")
    fi
  done
done

(cd dist && zip -r "${out_name}.zip" "$(basename "$dist_dir")")
echo "Wrote dist/${out_name}.zip"
