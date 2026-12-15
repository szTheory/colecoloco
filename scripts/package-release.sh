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

# Every required source file must exist before anything is copied.
for need in LICENSE NOTICE README.md CHANGELOG.md THIRD-PARTY-NOTICES.md \
    third_party/NOTICE.z80 docs/owner-probe.md fixtures/README.md \
    fixtures/manifest.json; do
  if [ ! -f "$root/$need" ]; then
    echo "package: missing $need" >&2
    exit 1
  fi
done

cd "$root/libretro"
make
rm -f colecoloco_probe
make probe PROBE_LDFLAGS=-static

# A statically linked executable has no dynamic-loader program header.
# Capture readelf first: a missing or failing readelf must fail the check,
# not read as "no INTERP header".
if ! headers=$(readelf -lW colecoloco_probe); then
  echo "package: cannot read probe program headers" >&2
  exit 1
fi
if printf '%s\n' "$headers" | grep -q INTERP; then
  echo "package: probe is not statically linked" >&2
  exit 1
fi

version=$(sed -n 's/^display_version = "\(.*\)"$/\1/p' colecoloco_libretro.info)
if [ -z "$version" ]; then
  echo "could not read display_version from colecoloco_libretro.info" >&2
  exit 1
fi

name="colecoloco-libretro-linux-x86_64-$version"
dist="$root/dist"
rm -rf "$dist/$name" "$dist/$name.tar.gz"
mkdir -p "$dist/$name"

cp colecoloco_libretro.so colecoloco_libretro.info colecoloco_probe "$dist/$name/"
cp "$root/LICENSE" "$root/NOTICE" "$root/README.md" "$root/CHANGELOG.md" \
  "$root/THIRD-PARTY-NOTICES.md" "$dist/$name/"
cp "$root/third_party/NOTICE.z80" "$dist/$name/NOTICE.z80"
mkdir -p "$dist/$name/third_party" "$dist/$name/docs" "$dist/$name/fixtures"
cp "$root/third_party/NOTICE.z80" "$dist/$name/third_party/NOTICE.z80"
cp "$root"/docs/*.md "$dist/$name/docs/"
cp "$root/fixtures/README.md" "$root/fixtures/manifest.json" "$dist/$name/fixtures/"

# Every relative link in every staged markdown file must resolve to a staged file.
python3 - "$dist/$name" <<'PY'
import os, re, sys
top = os.path.realpath(sys.argv[1])
inline = re.compile(r'\]\(([^)\s]+)')
refdef = re.compile(r'^\s*\[[^\]]+\]:\s*(\S+)', re.M)
bad = None
for base, _dirs, files in os.walk(top):
    for f in sorted(files):
        if not f.endswith('.md'):
            continue
        path = os.path.join(base, f)
        staged = os.path.relpath(path, top)
        text = open(path, encoding='utf-8').read()
        for target in inline.findall(text) + refdef.findall(text):
            if re.match(r'(https?:|mailto:|#)', target):
                continue
            target = target.split('#', 1)[0]
            if not target:
                continue
            full = os.path.realpath(os.path.join(base, target))
            if not full.startswith(top + os.sep) or not os.path.isfile(full):
                bad = (staged, target)
                break
        if bad:
            break
    if bad:
        break
if bad:
    print("package: dead link in %s: %s" % bad, file=sys.stderr)
    sys.exit(1)
PY

SUMS="colecoloco_libretro.so colecoloco_libretro.info colecoloco_probe"
if command -v sha256sum >/dev/null 2>&1; then
  ( cd "$dist/$name" && sha256sum $SUMS > SHA256SUMS )
  ( cd "$dist" && tar -czf "$name.tar.gz" "$name" && sha256sum "$name.tar.gz" > SHA256SUMS )
else
  ( cd "$dist/$name" && shasum -a 256 $SUMS > SHA256SUMS )
  ( cd "$dist" && tar -czf "$name.tar.gz" "$name" && shasum -a 256 "$name.tar.gz" > SHA256SUMS )
fi

echo "wrote $dist/$name.tar.gz"
cat "$dist/SHA256SUMS"
