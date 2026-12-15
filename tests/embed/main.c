#include <colecoloco.h>

#include <stdio.h>
#include <string.h>

void parent_z80_twin(void);

/* A host that embeds ColecoLoco: public header only, synthetic boot route. */
int main(void) {
    const cv_machine_config config = {
        CV_PROFILE_BASE_NTSC, CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM, {NULL, 0}
    };
    cv_machine *machine = NULL;
    uint8_t palette[CV_PALETTE_RGB888_BYTES];
    cv_status status;

    /* Cyan is entry 7 and white is entry 15; no machine is needed. */
    if (cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, palette, sizeof(palette)) != CV_STATUS_OK ||
        palette[21] != 0x42 || palette[22] != 0xEC || palette[23] != 0xF5 ||
        palette[45] != 0xFF || palette[46] != 0xFF || palette[47] != 0xFF) {
        fprintf(stderr, "embedding parent: palette refused or wrong\n");
        return 1;
    }
    if (CV_NTSC_CPU_CLOCK_HZ != 3579545 || CV_NTSC_FIELD_TICKS != 59736 ||
        CV_NTSC_MAX_FIELD_AUDIO_SAMPLES != 802 || CV_STATE_SCHEMA_VERSION != 1) {
        fprintf(stderr, "embedding parent: a public constant changed\n");
        return 1;
    }
    if (strcmp(CV_VERSION_STRING, "0.5.0") != 0) {
        fprintf(stderr, "embedding parent: header version is %s\n", CV_VERSION_STRING);
        return 1;
    }
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fprintf(stderr, "embedding parent: machine refused with status %d\n", (int)status);
        return 1;
    }
    cv_machine_destroy(machine);
    parent_z80_twin();
    return 0;
}
