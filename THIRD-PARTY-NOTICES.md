# Third-party notices

This file lists third-party terms for material used by the ColecoLoco core. ColecoLoco's own license is described under "Project license" below.

## Z80 source

The core vendors the floooh/chips Z80 core. The upstream project is
[floooh/chips](https://github.com/floooh/chips) at commit
`7ef8776f637a6424ac615da64de6b968b06de791`. The license terms are in
[third_party/NOTICE.z80](third_party/NOTICE.z80); the upstream URL, commit,
vendored path and digest are recorded in `third_party/manifest.json` in the
source tree.

## Project license

ColecoLoco is licensed under the Apache License, Version 2.0; see
[LICENSE](LICENSE) and [NOTICE](NOTICE). The vendored Z80 keeps its
zlib/libpng terms.

The `libretro/libretro.h` entry in [NOTICE](NOTICE) applies only to the libretro
adapter in the public repository's `libretro/` directory. The core library and
its installed package do not contain that file.
