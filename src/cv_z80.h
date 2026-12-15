#ifndef COLECOLOCO_CV_Z80_H
#define COLECOLOCO_CV_Z80_H

/* Give the vendored Z80 external functions project-specific names, so that a
   host can link ColecoLoco beside another core built from the same z80.h.
   Include this header instead of z80.h; the vendored file stays unchanged. */
#define z80_init cv_z80_init
#define z80_reset cv_z80_reset
#define z80_tick cv_z80_tick
#define z80_prefetch cv_z80_prefetch
#define z80_opdone cv_z80_opdone

#include "z80.h"

#endif
