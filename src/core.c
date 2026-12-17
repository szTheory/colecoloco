#include "internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "shim.inc"

#if defined(COLECO_ENABLE_TEST_SEAMS)
/* Lets a check ask a built archive whether it is instrumented. */
const unsigned char cv_test_seams_marker = 1;
#endif

static bool cv_span_is_consistent(cv_byte_span span) {
    return span.size == 0 || span.data != NULL;
}

cv_status cv_machine_create(const cv_machine_config *config, cv_machine **out) {
    cv_machine *machine;

    if (out == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    *out = NULL;
    if (config == NULL || !cv_span_is_consistent(config->firmware)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (config->profile != CV_PROFILE_BASE_NTSC) {
        return CV_STATUS_UNSUPPORTED_PROFILE;
    }
    if (config->boot_route == CV_BOOT_NORMAL_FIRMWARE) {
        if (config->firmware.size == 0) {
            return CV_STATUS_FIRMWARE_REQUIRED;
        }
        if (config->firmware.size > CV_FIRMWARE_SIZE_BYTES) {
            return CV_STATUS_CONTENT_TOO_LARGE;
        }
        if (config->firmware.size < CV_FIRMWARE_SIZE_BYTES) {
            return CV_STATUS_CONTENT_INVALID;
        }
    } else if (config->boot_route != CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM ||
               config->firmware.size != 0) {
        return CV_STATUS_UNSUPPORTED_BOOT_ROUTE;
    }

    machine = (cv_machine *)calloc(1, sizeof(*machine));
    if (machine == NULL) {
        return CV_STATUS_NO_MEMORY;
    }
    machine->profile = config->profile;
    machine->boot_route = config->boot_route;
    machine->cartridge_kind = CV_CARTRIDGE_NONE;
    if (config->boot_route == CV_BOOT_NORMAL_FIRMWARE) {
        memcpy(machine->firmware, config->firmware.data, CV_FIRMWARE_SIZE_BYTES);
    } else {
        memcpy(machine->firmware, cv_original_synthetic_shim, sizeof(machine->firmware));
    }
    machine->firmware_digest = cv_state_fnv1a64(machine->firmware, CV_BIOS_SIZE);
    cv_vdp_reset(machine, true);
    cv_input_reset(machine);
    cv_psg_reset(machine);
    machine->pins = cv_cpu_reset(machine);
    *out = machine;
    return CV_STATUS_OK;
}

void cv_machine_destroy(cv_machine *machine) {
    if (machine != NULL) {
        free(machine->cartridge);
        free(machine);
    }
}

cv_status cv_machine_reset(cv_machine *machine) {
    if (machine == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    machine->guest_ticks = 0;
    machine->cartridge_bank = 0;
    cv_vdp_reset(machine, false);
    cv_input_reset(machine);
    cv_psg_reset(machine);
    machine->pins = cv_cpu_reset(machine);
    machine->m1_wait_issued = false;
    machine->bus_cycle_active = false;
    machine->write_serviced = false;
    machine->bus_signature = 0;
    return CV_STATUS_OK;
}

/* Shared by both loaders after admission. The replacement is allocated before
   the old image is freed, so a failure leaves the session unchanged. */
static cv_status cv_machine_install_cartridge(cv_machine *machine, cv_byte_span image,
                                              cv_cartridge_kind kind) {
    uint8_t *replacement = (uint8_t *)malloc(image.size);

    if (replacement == NULL) {
        return CV_STATUS_NO_MEMORY;
    }
    memcpy(replacement, image.data, image.size);
    free(machine->cartridge);
    machine->cartridge = replacement;
    machine->cartridge_size = (uint32_t)image.size;
    machine->cartridge_kind = kind;
    machine->cartridge_bank = 0;
    machine->cartridge_digest = cv_state_fnv1a64(machine->cartridge, image.size);
    memset(machine->ram, 0, sizeof(machine->ram));
    machine->guest_ticks = 0;
    cv_vdp_reset(machine, true);
    cv_input_reset(machine);
    cv_psg_reset(machine);
    machine->pins = cv_cpu_reset(machine);
    machine->m1_wait_issued = false;
    machine->bus_cycle_active = false;
    machine->write_serviced = false;
    machine->bus_signature = 0;
    return CV_STATUS_OK;
}

cv_status cv_machine_load_flat_cartridge(cv_machine *machine, cv_byte_span image) {
    if (machine == NULL || !cv_span_is_consistent(image)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (image.size > CV_CART_SIZE) {
        return CV_STATUS_CONTENT_TOO_LARGE;
    }
    if (image.size == 0u || image.data == NULL) {
        return CV_STATUS_CONTENT_INVALID;
    }
    return cv_machine_install_cartridge(machine, image, CV_CARTRIDGE_FLAT_ROM);
}

static bool cv_megacart_size_is_admitted(size_t size) {
    return size == CV_MEGACART_SIZE_64K_BYTES || size == CV_MEGACART_SIZE_128K_BYTES ||
           size == CV_MEGACART_SIZE_256K_BYTES || size == CV_MEGACART_SIZE_512K_BYTES ||
           size == CV_MEGACART_SIZE_1024K_BYTES;
}

cv_status cv_machine_load_megacart(cv_machine *machine, cv_byte_span image) {
    if (machine == NULL || !cv_span_is_consistent(image)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (image.size > CV_MEGACART_SIZE_1024K_BYTES) {
        return CV_STATUS_CONTENT_TOO_LARGE;
    }
    if (!cv_megacart_size_is_admitted(image.size) || image.data == NULL) {
        return CV_STATUS_CONTENT_INVALID;
    }
    return cv_machine_install_cartridge(machine, image, CV_CARTRIDGE_MEGACART);
}

cv_status cv_machine_get_profile_info(const cv_machine *machine, cv_profile_info *out) {
    if (machine == NULL || out == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    memset(out, 0, sizeof(*out));
    out->profile = machine->profile;
    out->boot_route = machine->boot_route;
    out->cartridge = machine->cartridge_kind;
    out->guest_time_unit = CV_TIME_UNIT_CPU_T_STATE;
    out->ticks_per_second_numerator = (uint64_t)CV_NTSC_CPU_CLOCK_HZ;
    out->ticks_per_second_denominator = UINT64_C(1);
    out->max_advance_ticks = CV_MAX_ADVANCE_TICKS;
    out->hardware_devices = CV_DEVICE_Z80A | CV_DEVICE_BASE_RAM | CV_DEVICE_VDP |
                            CV_DEVICE_PSG | CV_DEVICE_CONTROLLER_PORT_1 |
                            CV_DEVICE_CONTROLLER_PORT_2;
    out->cartridge_size_bytes = machine->cartridge_size;
    return CV_STATUS_OK;
}

cv_status cv_machine_get_capabilities(const cv_machine *machine, cv_capability_mask *out) {
    if (machine == NULL || out == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    *out = CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK | CV_CAP_VIDEO_INDEXED_FRAME |
           CV_CAP_STANDARD_CONTROLLER_INPUT | CV_CAP_AUDIO_PCM_S16_MONO |
           CV_CAP_VIDEO_SPRITES | CV_CAP_VIDEO_COLLISION_STATUS |
           CV_CAP_VIDEO_GRAPHICS_II | CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE |
           CV_CAP_SAVE_STATE | CV_CAP_RAM_WRITE | CV_CAP_VIDEO_TEXT |
           CV_CAP_VIDEO_MULTICOLOR | CV_CAP_MEGACART;
    return CV_STATUS_OK;
}

cv_status cv_machine_get_video_status(const cv_machine *machine, cv_video_status_info *out) {
    if (machine == NULL || out == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->vdp.has_completed_field) {
        return CV_STATUS_VIDEO_NOT_READY;
    }
    memset(out, 0, sizeof(*out));
    out->supported = machine->vdp.completed_supported ? 1u : 0u;
    out->latched_mode = (uint32_t)machine->vdp.completed_mode;
    out->refusal_reason = (uint32_t)machine->vdp.completed_refusal;
    out->frame_number = machine->vdp.completed_frame_number;
    out->completed_at_tick = machine->vdp.completed_at_tick;
    return CV_STATUS_OK;
}

cv_status cv_machine_peek_ram(const cv_machine *machine, uint16_t guest_address,
                              uint8_t *out_byte) {
    if (machine == NULL || out_byte == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (guest_address < UINT16_C(0x6000) || guest_address > UINT16_C(0x7FFF)) {
        return CV_STATUS_NOT_RAM;
    }
    *out_byte = machine->ram[guest_address & UINT16_C(0x03FF)];
    return CV_STATUS_OK;
}

cv_status cv_machine_get_memory_span(cv_machine *machine, cv_memory_region region,
                                     cv_mutable_byte_span *out) {
    if (machine == NULL || out == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (region != CV_MEMORY_SYSTEM_RAM) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    out->data = machine->ram;
    out->size = CV_RAM_SIZE_BYTES;
    return CV_STATUS_OK;
}

cv_status cv_machine_advance(cv_machine *machine, uint64_t tick_budget,
                             cv_advance_result *out) {
    cv_advance_result result;
    cv_psg_state *psg;
    uint64_t tick;
    uint64_t predicted_phase;
    uint64_t predicted_sample_count;
    uint64_t first_guest_tick;
    uint64_t first_sample_index;
    uint32_t emitted_samples = 0;

    if (machine == NULL || out == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (machine->cartridge == NULL) {
        return CV_STATUS_CARTRIDGE_REQUIRED;
    }
    if (tick_budget == 0 || tick_budget > CV_MAX_ADVANCE_TICKS) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (UINT64_MAX - machine->guest_ticks < tick_budget) {
        return CV_STATUS_TIME_OVERFLOW;
    }

    psg = &machine->psg;
    predicted_phase = (uint64_t)psg->sample_phase +
                      tick_budget * (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ;
    predicted_sample_count = predicted_phase / (uint64_t)CV_NTSC_CPU_CLOCK_HZ;
    if (UINT64_MAX - psg->sample_index < predicted_sample_count) {
        return CV_STATUS_TIME_OVERFLOW;
    }

    first_guest_tick = machine->guest_ticks;
    first_sample_index = psg->sample_index;
    psg->block_available = false;
    psg->block_sample_count = 0;
    for (tick = 0; tick < tick_budget; ++tick) {
        const uint64_t completed_tick = machine->guest_ticks + UINT64_C(1);
        uint64_t phase;
        machine->pins = cv_cpu_tick(machine);
        cv_vdp_advance_tick(machine, completed_tick);
        cv_psg_advance_tick(machine);
        /* At most 75 ticks of +/-16384, so the sum cannot overflow. */
        psg->sample_sum += cv_psg_mix(machine);
        phase = (uint64_t)psg->sample_phase +
                (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ;
        if (phase >= (uint64_t)CV_NTSC_CPU_CLOCK_HZ) {
            /* The interval held 74 or 75 ticks: the average of the mix over
               them, truncated toward zero. */
            const int32_t ticks =
                (int32_t)(phase / (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ);
            phase -= (uint64_t)CV_NTSC_CPU_CLOCK_HZ;
            psg->audio_samples[emitted_samples++] =
                (int16_t)(psg->sample_sum / ticks);
            psg->sample_sum = 0;
            ++psg->sample_index;
        }
        psg->sample_phase = (uint32_t)phase;
        machine->guest_ticks = completed_tick;
    }
    psg->block_sample_count = emitted_samples;
    psg->block_first_sample_index = first_sample_index;
    psg->block_guest_tick_begin = first_guest_tick;
    psg->block_guest_tick_end = machine->guest_ticks;
    psg->block_available = true;
    result.ticks_advanced = tick_budget;
    result.stop_reason = CV_ADVANCE_BUDGET_EXHAUSTED;
    result.cpu_state = (machine->pins & Z80_HALT) != 0 ? CV_CPU_HALTED : CV_CPU_RUNNING;
    *out = result;
    return CV_STATUS_OK;
}

static bool cv_audio_ranges_overlap(const void *first, size_t first_size,
                                   const void *second, size_t second_size) {
    const uintptr_t first_begin = (uintptr_t)first;
    const uintptr_t second_begin = (uintptr_t)second;
    uintptr_t first_end;
    uintptr_t second_end;

    if ((uintmax_t)first_size > (uintmax_t)(UINTPTR_MAX - first_begin) ||
        (uintmax_t)second_size > (uintmax_t)(UINTPTR_MAX - second_begin)) {
        return true;
    }
    first_end = first_begin + (uintptr_t)first_size;
    second_end = second_begin + (uintptr_t)second_size;
    return first_begin < second_end && second_begin < first_end;
}

cv_status cv_machine_copy_audio_block(const cv_machine *machine, int16_t *samples,
                                     size_t sample_capacity,
                                     cv_audio_block_info *out_info) {
    const uint32_t sample_count = machine != NULL ? machine->psg.block_sample_count : 0;
    size_t copied_bytes = 0;

    if (machine == NULL || out_info == NULL ||
        (samples == NULL && sample_capacity != 0)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->psg.block_available) return CV_STATUS_AUDIO_NOT_READY;
    if (sample_count != 0 && samples == NULL) return CV_STATUS_INVALID_ARGUMENT;
    if (sample_capacity < sample_count) return CV_STATUS_AUDIO_BUFFER_TOO_SMALL;
    if (sample_count != 0) {
#if SIZE_MAX / 2u < UINT32_MAX /* only a narrow size_t can overflow */
        if ((uintmax_t)sample_count > (uintmax_t)(SIZE_MAX / sizeof(*samples))) {
            return CV_STATUS_INVALID_ARGUMENT;
        }
#endif
        copied_bytes = (size_t)sample_count * sizeof(*samples);
        if (cv_audio_ranges_overlap(samples, copied_bytes, out_info, sizeof(*out_info))) {
            return CV_STATUS_INVALID_ARGUMENT;
        }
    }

    if (sample_count != 0) {
        memmove(samples, machine->psg.audio_samples, copied_bytes);
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->sample_rate_hz = CV_AUDIO_SAMPLE_RATE_HZ;
    out_info->format = CV_AUDIO_FORMAT_S16_MONO;
    out_info->sample_count = sample_count;
    out_info->reserved = 0;
    out_info->first_sample_index = machine->psg.block_first_sample_index;
    out_info->guest_tick_begin = machine->psg.block_guest_tick_begin;
    out_info->guest_tick_end = machine->psg.block_guest_tick_end;
    return CV_STATUS_OK;
}
