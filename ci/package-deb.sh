#!/usr/bin/env bash
# Makes the .deb out of a configured and built tree (build/), with the install
# rules and CPACK_* settings in CMakeLists.txt.
set -euo pipefail

arch="$1"  # x86_64 or arm64, for the file name

workdir="$(mktemp -d)"
mkdir -p dist
(cd build && cpack -G DEB)
dpkg-deb -R build/vcdplayer_*.deb "$workdir/package"

# dpkg-shlibdeps names the libraries' packages the way this Ubuntu (24.04)
# does. Debian 13 and the Ubuntus after this one have dropped the "t64" from
# most of Qt's, and the package couldn't be installed there: take either.
control="$workdir/package/DEBIAN/control"
sed -i -E '/^Depends:/ s/\b(libqt6[a-z0-9]+)t64( \([^)]*\))?/\1t64\2 | \1\2/g' "$control"
grep -q '^Depends:.*libqt6gui6t64 .*| libqt6gui6 ' "$control" || {
  echo "Qt's packages aren't called what this script expects:" >&2
  cat "$control" >&2
  exit 1
}

# xz rather than Ubuntu's zstd, which older tools can't unpack.
dpkg-deb -Zxz --root-owner-group -b "$workdir/package" "dist/VCDPlayer-linux-${arch}.deb"
rm -rf "$workdir"
dpkg-deb --info "dist/VCDPlayer-linux-${arch}.deb"
