#!/bin/sh
# Package the Linux x86_64 libretro release artifact and checksums.
# SPDX-License-Identifier: Apache-2.0
set -eu

case "$(uname -s)" in
  Linux) ;;
  *)
    echo "package-release.sh must run on Linux (or in the Linux build container)" >&2
    exit 1
    ;;
esac

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root/libretro"
make

version=$(sed -n 's/^display_version = "\(.*\)"$/\1/p' colecoloco_libretro.info)
if [ -z "$version" ]; then
  echo "could not read display_version from colecoloco_libretro.info" >&2
  exit 1
fi

name="colecoloco-libretro-linux-x86_64-$version"
dist="$root/dist"
rm -rf "$dist/$name" "$dist/$name.tar.gz"
mkdir -p "$dist/$name"

cp colecoloco_libretro.so colecoloco_libretro.info "$dist/$name/"
cp "$root/LICENSE" "$root/NOTICE" "$root/README.md" "$root/CHANGELOG.md" "$dist/$name/"
cp "$root/third_party/NOTICE.z80" "$dist/$name/NOTICE.z80"

if command -v sha256sum >/dev/null 2>&1; then
  ( cd "$dist/$name" && sha256sum colecoloco_libretro.so colecoloco_libretro.info > SHA256SUMS )
  ( cd "$dist" && tar -czf "$name.tar.gz" "$name" && sha256sum "$name.tar.gz" > SHA256SUMS )
else
  ( cd "$dist/$name" && shasum -a 256 colecoloco_libretro.so colecoloco_libretro.info > SHA256SUMS )
  ( cd "$dist" && tar -czf "$name.tar.gz" "$name" && shasum -a 256 "$name.tar.gz" > SHA256SUMS )
fi

echo "wrote $dist/$name.tar.gz"
cat "$dist/SHA256SUMS"
