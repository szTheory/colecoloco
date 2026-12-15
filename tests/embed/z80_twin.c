/* A second Z80 implementation built from the same vendored header, standing in
   for another core linked into the same host. It must not collide with
   ColecoLoco's copy. */
#define CHIPS_IMPL
#include "z80.h"

void parent_z80_twin(void) {
    z80_t cpu;
    (void)z80_init(&cpu);
}
