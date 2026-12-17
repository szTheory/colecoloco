#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *message) {
    fprintf(stderr, "PSG contract failure: %s\n", message);
    return 0;
}

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) return fail(message); \
    } while (0)

static cv_machine *create_machine(void) {
    cv_machine_config config = {
        CV_PROFILE_BASE_NTSC,
        CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM,
        {NULL, 0}
    };
    cv_machine *machine = NULL;
    if (cv_machine_create(&config, &machine) != CV_STATUS_OK || machine == NULL) return NULL;
    return machine;
}

static cv_machine *make_machine(const uint8_t *cartridge) {
    cv_machine *machine = create_machine();
    if (machine == NULL) return NULL;
    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        cv_machine_destroy(machine);
        return NULL;
    }
    return machine;
}

/* Sample k averages the ticks after boundary ceil(k*3579545/48000) up to and
   including boundary ceil((k+1)*3579545/48000), truncated toward zero. */
static uint64_t sample_boundary(uint64_t sample) {
    return (sample * UINT64_C(3579545) + UINT64_C(47999)) / UINT64_C(48000);
}

static int16_t literal_average(uint64_t sample, int (*level_at)(uint64_t tick)) {
    const uint64_t first = sample_boundary(sample) + UINT64_C(1);
    const uint64_t last = sample_boundary(sample + UINT64_C(1));
    int32_t sum = 0;
    uint64_t tick;
    for (tick = first; tick <= last; ++tick) sum += level_at(tick);
    return (int16_t)(sum / (int32_t)(last - first + UINT64_C(1)));
}

/* Period 52 over the /16 divider: the output toggles every 832 ticks. */
static int period_52_level(uint64_t tick) {
    return (tick / UINT64_C(832)) % 2u != 0 ? 4096 : -4096;
}

/* Period 3: the output toggles every 48 ticks, more than once per sample. */
static int period_3_level(uint64_t tick) {
    return (tick / UINT64_C(48)) % 2u != 0 ? 4096 : -4096;
}

/* Noise shifts every 512 ticks when the control write precedes the advance. */
static const char *noise_level_bits;
static int noise_level(uint64_t tick) {
    const uint64_t shifts = tick / UINT64_C(512);
    return shifts != 0 && noise_level_bits[shifts - 1u] != '0' ? 4096 : -4096;
}

static int test_averaged_guest_write_anchors(void) {
    static const uint8_t program[] = {
        0x31, 0xFF, 0x7F,             /* LD SP,$7FFF */
        0x3E, 0x3F, 0xD3, 0xE0,       /* noise volume off */
        0x3E, 0x84, 0xD3, 0xE0,       /* tone 0 low period */
        0x3E, 0x03, 0xD3, 0xE0,       /* tone 0 high period */
        0x3E, 0x90, 0xD3, 0xE0,       /* tone 0 full volume, accepted on tick 193 */
        0x76
    };
    /* Sample 2 covers ticks 151..224, so 32 of its 74 ticks are open:
       -4096 * 32 / 74 = -1771. A point sample there would be -4096. */
    static const int16_t expected[4] = {0, 0, -1771, -4096};
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    int16_t samples[4] = {1, 1, 1, 1};
    cv_machine *machine;
    cv_advance_result advanced;
    cv_audio_block_info info;

    REQUIRE(cartridge != NULL, "could not allocate the averaged-anchor cartridge");
    memcpy(cartridge, program, sizeof(program));
    machine = make_machine(cartridge);
    REQUIRE(machine != NULL, "could not create the averaged-anchor machine");
    REQUIRE(cv_machine_advance(machine, UINT64_C(299), &advanced) == CV_STATUS_OK &&
                cv_machine_copy_audio_block(machine, samples, 4, &info) == CV_STATUS_OK &&
                info.sample_count == 4,
            "the averaged-anchor guest did not publish four samples");
    REQUIRE(memcmp(samples, expected, sizeof(expected)) == 0,
            "guest write anchors did not match the averaged 0, 0, -1771, -4096");
    REQUIRE(samples[2] != -4096, "sample 2 was a point sample rather than an average");
    cv_machine_destroy(machine);
    free(cartridge);
    return 1;
}

static int test_averaged_transitions_and_splits(void) {
    enum { TOTAL_TICKS = 5000, TOTAL_SAMPLES = 67 };
    static const uint32_t steps[3] = {TOTAL_TICKS, 1, 37};
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    int16_t block[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    int16_t runs[3][TOTAL_SAMPLES];
    int16_t mirrored[TOTAL_SAMPLES];
    size_t run;
    size_t index;

    REQUIRE(cartridge != NULL, "could not allocate the split cartridge");
    cartridge[0] = UINT8_C(0x76);
    for (run = 0; run < 4; ++run) {
        const uint32_t step = run < 3 ? steps[run] : TOTAL_TICKS;
        int16_t *out = run < 3 ? runs[run] : mirrored;
        cv_machine *machine = make_machine(cartridge);
        cv_advance_result advanced;
        cv_audio_block_info info;
        uint32_t done = 0;
        size_t count = 0;

        REQUIRE(machine != NULL, "could not create a split machine");
        cv_psg_write(machine, UINT8_C(0x83));
        cv_psg_write(machine, UINT8_C(0x00));
        cv_psg_write(machine, UINT8_C(0x90));
        if (run == 3) machine->psg.tone_output[0] = 1;
        while (done < TOTAL_TICKS) {
            const uint32_t budget = TOTAL_TICKS - done < step ? TOTAL_TICKS - done : step;
            REQUIRE(cv_machine_advance(machine, budget, &advanced) == CV_STATUS_OK &&
                        cv_machine_copy_audio_block(machine, block,
                                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                                    &info) == CV_STATUS_OK &&
                        count + info.sample_count <= TOTAL_SAMPLES,
                    "a split advance did not publish a bounded block");
            memcpy(out + count, block, info.sample_count * sizeof(*block));
            count += info.sample_count;
            done += budget;
        }
        REQUIRE(count == TOTAL_SAMPLES, "a split run lost or added samples");
        cv_machine_destroy(machine);
    }
    for (index = 0; index < TOTAL_SAMPLES; ++index) {
        const int16_t expected = literal_average((uint64_t)index, period_3_level);
        REQUIRE(runs[0][index] == expected,
                "an averaged transition did not match the independent square rule");
        REQUIRE(runs[1][index] == expected && runs[2][index] == expected,
                "splitting an advance changed the averaged PCM");
        REQUIRE(mirrored[index] == (int16_t)-expected,
                "positive and negative transitions did not mirror each other");
    }
    free(cartridge);
    return 1;
}

static int test_real_cpu_psg_ready_red_probe(void) {
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *machine = NULL;
    cv_advance_result advanced;
    unsigned int e0_write_events = 0;
    unsigned int e1_write_events = 0;
    unsigned int psg_wait_events = 0;
    unsigned int psg_wait_starts = 0;
    uint8_t previous_busy_edges = 0;
    bool stale_psg_wait = false;
    size_t index;
    int result = 0;

    REQUIRE(cartridge != NULL, "could not allocate real-CPU PSG probe cartridge");
    cartridge[0] = UINT8_C(0x3E); /* LD A,$3F */
    cartridge[1] = UINT8_C(0x3F);
    cartridge[2] = UINT8_C(0xD3); /* OUT ($E0),A */
    cartridge[3] = UINT8_C(0xE0);
    cartridge[4] = UINT8_C(0x3E); /* LD A,$84 */
    cartridge[5] = UINT8_C(0x84);
    cartridge[6] = UINT8_C(0xD3); /* OUT ($E1),A */
    cartridge[7] = UINT8_C(0xE1);
    cartridge[8] = UINT8_C(0x76); /* HALT */
    machine = make_machine(cartridge);
    REQUIRE(machine != NULL, "could not create real-CPU PSG probe machine");
    cv_test_reset_observations(machine);
    REQUIRE(cv_machine_advance(machine, UINT64_C(512), &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == UINT64_C(512),
            "real CPU did not execute the bounded PSG probe");

    for (index = 0; index < machine->test_bus_trace_count; ++index) {
        const uint64_t pins = machine->test_bus_trace[index].pins;
        const uint16_t port = Z80_GET_ADDR(pins);
        if ((pins & (Z80_IORQ | Z80_WR)) == (Z80_IORQ | Z80_WR)) {
            const uint8_t low = (uint8_t)port;
            if (low == UINT8_C(0xE0)) {
                ++e0_write_events;
            } else if (low == UINT8_C(0xE1)) {
                ++e1_write_events;
            }
        }
    }
    for (index = 0; index < machine->test_wait_trace_count; ++index) {
        const cv_test_wait_event *event = &machine->test_wait_trace[index];
        if (event->psg_busy_edges != 0) {
            if (event->non_psg_wait) {
                return fail("PSG READY trace merged with an independent wait or skipped an edge");
            }
            if (event->psg_busy_edges == UINT8_C(32)) {
                ++psg_wait_starts;
            } else if (previous_busy_edges == 0 ||
                       event->psg_busy_edges + UINT8_C(1) != previous_busy_edges) {
                return fail("PSG READY trace skipped an edge during a busy interval");
            }
            previous_busy_edges = event->psg_busy_edges;
            ++psg_wait_events;
        } else {
            if (!event->non_psg_wait) stale_psg_wait = true;
            previous_busy_edges = 0;
        }
    }
    fprintf(stderr, "PSG CPU probe: E0/E1 request events=%u/%u, accepted=%u, busy WAIT events=%u, starts=%u\n",
            e0_write_events, e1_write_events,
            machine->test_io_dispatches[CV_TEST_IO_E0_WRITE],
            psg_wait_events, psg_wait_starts);
    REQUIRE(e0_write_events >= 1 && e1_write_events >= 1 &&
                machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] == 2,
            "both real PSG writes were not observed and accepted exactly once each");
    REQUIRE(psg_wait_events == 64 && psg_wait_starts == 2,
            "each accepted PSG write did not expose its full 32-edge busy interval");
    REQUIRE(!stale_psg_wait && !machine->test_wait_trace_overflow &&
                (machine->pins & Z80_WAIT) == 0,
            "PSG READY release left a stale WAIT contribution or overflowed its trace");
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(cartridge);
    return result;
}

static int test_independent_wait_outlives_psg_ready(void) {
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *machine = NULL;
    cv_advance_result advanced;
    size_t ticks = 0;
    size_t trace_start;
    size_t index;
    bool observed_wait_overlap = false;
    int result = 0;

    if (cartridge == NULL) {
        fail("could not allocate independent-WAIT PSG probe cartridge");
        goto cleanup;
    }
    cartridge[0] = UINT8_C(0x3E); /* LD A,$90 */
    cartridge[1] = UINT8_C(0x90);
    cartridge[2] = UINT8_C(0xD3); /* OUT ($E0),A */
    cartridge[3] = UINT8_C(0xE0);
    cartridge[4] = UINT8_C(0x76); /* HALT */
    machine = make_machine(cartridge);
    if (machine == NULL) {
        fail("could not create independent-WAIT PSG probe machine");
        goto cleanup;
    }
    cv_test_reset_observations(machine);

    while (machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] == 0 && ticks < 128) {
        if (cv_machine_advance(machine, 1, &advanced) != CV_STATUS_OK ||
            advanced.ticks_advanced != 1) {
            fail("CPU did not reach its first PSG write in the bounded probe");
            goto cleanup;
        }
        ++ticks;
    }
    if (machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] != 1 ||
        machine->psg.ready_busy_edges == 0) {
        fail("real CPU PSG write was not accepted exactly once with READY busy");
        goto cleanup;
    }

    trace_start = machine->test_wait_trace_count;
    machine->test_force_wait = true;
    if (cv_machine_advance(machine, 1, &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != 1 || !machine->non_psg_wait ||
        (machine->pins & Z80_WAIT) == 0 || machine->psg.ready_busy_edges == 0) {
        fail("independent WAIT did not join an active PSG READY interval");
        goto cleanup;
    }
    for (ticks = 0; machine->psg.ready_busy_edges != 0 && ticks < 40; ++ticks) {
        if (cv_machine_advance(machine, 1, &advanced) != CV_STATUS_OK ||
            advanced.ticks_advanced != 1) {
            fail("CPU/device time stopped before PSG READY released");
            goto cleanup;
        }
    }
    if (machine->psg.ready_busy_edges != 0 || !machine->test_force_wait ||
        !machine->non_psg_wait || (machine->pins & Z80_WAIT) == 0) {
        fail("PSG READY release cleared an independently asserted WAIT source");
        goto cleanup;
    }

    for (index = trace_start; index < machine->test_wait_trace_count; ++index) {
        const cv_test_wait_event *event = &machine->test_wait_trace[index];
        if (event->psg_busy_edges != 0 && event->non_psg_wait &&
            (event->pins & Z80_WAIT) != 0) {
            observed_wait_overlap = true;
            break;
        }
    }
    if (!observed_wait_overlap) {
        fail("wait trace did not show independent WAIT overlapping PSG READY");
        goto cleanup;
    }

    machine->test_force_wait = false;
    if (cv_machine_advance(machine, 1, &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != 1 || machine->non_psg_wait ||
        (machine->pins & Z80_WAIT) != 0 || cv_psg_busy(machine)) {
        fail("released independent WAIT left a stale combined WAIT pin");
        goto cleanup;
    }
    for (ticks = 0; ticks < 8; ++ticks) {
        if (cv_machine_advance(machine, 1, &advanced) != CV_STATUS_OK ||
            advanced.ticks_advanced != 1) {
            fail("CPU did not resume after independent WAIT release");
            goto cleanup;
        }
    }
    if (machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] != 1 ||
        machine->test_wait_trace_overflow) {
        fail("held PSG write repeated or independent-WAIT trace overflowed");
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(cartridge);
    return result;
}

static int test_register_protocol_and_phase(void) {
    cv_machine *machine = create_machine();
    cv_psg_state *psg;
    size_t channel;

    REQUIRE(machine != NULL, "could not create register protocol machine");
    psg = &machine->psg;
    cv_psg_reset(machine);
    REQUIRE(psg->tone_period[0] == 0 && psg->tone_period[1] == 0 &&
                psg->tone_period[2] == 0 && psg->latched_register == 0 &&
                psg->ready_busy_edges == 0 && psg->noise_lfsr == UINT16_C(0x4000),
            "reset did not establish the declared silent PSG state");
    for (channel = 0; channel < 4; ++channel) {
        REQUIRE(psg->attenuation[channel] == UINT8_C(15),
                "reset did not mute every output channel");
    }

    cv_psg_write(machine, UINT8_C(0x84));
    REQUIRE(psg->tone_period[0] == 4 && psg->ready_busy_edges == UINT8_C(32),
            "tone latch did not set the low period nibble or busy count");
    psg->tone_elapsed[0] = 17;
    psg->divider_phase = 5;
    cv_psg_write(machine, UINT8_C(0x03));
    REQUIRE(psg->tone_period[0] == 52 && psg->tone_elapsed[0] == 17 &&
                psg->divider_phase == 5,
            "tone continuation did not replace high bits while preserving divider phase");
    cv_psg_write(machine, UINT8_C(0x89));
    REQUIRE(psg->tone_period[0] == 57 && psg->latched_register == 0 &&
                psg->tone_elapsed[0] == 17,
            "a new latch did not replace tone low bits and select the register");
    cv_psg_write(machine, UINT8_C(0x02));
    REQUIRE(psg->tone_period[0] == 41 && psg->tone_elapsed[0] == 17,
            "tone continuation did not replace all six high bits");
    cv_psg_write(machine, UINT8_C(0x8F));
    cv_psg_write(machine, UINT8_C(0x7F));
    REQUIRE(psg->tone_period[0] == 1023 && psg->tone_elapsed[0] == 17,
            "tone period did not mask to ten bits or preserve elapsed phase");

    cv_psg_write(machine, UINT8_C(0xA5));
    cv_psg_write(machine, UINT8_C(0x06));
    REQUIRE(psg->tone_period[1] == 101,
            "tone channel two latch/data pair produced the wrong period");
    cv_psg_write(machine, UINT8_C(0xC7));
    cv_psg_write(machine, UINT8_C(0x02));
    REQUIRE(psg->tone_period[2] == 39,
            "tone channel three latch/data pair produced the wrong period");

    cv_psg_write(machine, UINT8_C(0x95));
    REQUIRE(psg->attenuation[0] == 5,
            "tone-zero volume latch selected the wrong attenuation value");
    cv_psg_write(machine, UINT8_C(0x03));
    REQUIRE(psg->attenuation[0] == 3,
            "volume continuation did not update the latched attenuation");
    cv_psg_write(machine, UINT8_C(0xB6));
    cv_psg_write(machine, UINT8_C(0x12));
    REQUIRE(psg->attenuation[1] == 2,
            "tone-one volume latch/data pair did not update its low four bits");
    cv_psg_write(machine, UINT8_C(0xD4));
    REQUIRE(psg->attenuation[2] == 4 && psg->latched_register == 5,
            "tone-two volume latch selected the wrong attenuation register");
    cv_psg_write(machine, UINT8_C(0x0D));
    REQUIRE(psg->attenuation[2] == 13 && psg->latched_register == 5,
            "tone-two volume continuation changed its latch or failed to mask low bits");
    cv_psg_write(machine, UINT8_C(0xF6));
    REQUIRE(psg->attenuation[3] == 6 && psg->latched_register == 7,
            "noise volume latch selected the wrong attenuation register");
    cv_psg_write(machine, UINT8_C(0x0A));
    REQUIRE(psg->attenuation[3] == 10 && psg->latched_register == 7,
            "noise volume continuation changed its latch or failed to update low bits");

    psg->noise_lfsr = 1;
    psg->noise_elapsed = 73;
    psg->noise_output = 1;
    cv_psg_write(machine, UINT8_C(0xE8));
    REQUIRE(psg->noise_control == 0 && psg->noise_lfsr == UINT16_C(0x4000) &&
                psg->noise_elapsed == 0 && psg->noise_output == 0,
            "noise latch bit 3 was not ignored or did not reload the noise state");
    psg->noise_elapsed = 9;
    cv_psg_write(machine, UINT8_C(0x07));
    REQUIRE(psg->noise_control == 7 && psg->noise_lfsr == UINT16_C(0x4000) &&
                psg->noise_elapsed == 0 && psg->noise_output == 0,
            "noise continuation did not update the low three bits and restart noise");

    psg->tone_elapsed[0] = 100;
    cv_psg_write(machine, UINT8_C(0x82));
    cv_psg_write(machine, UINT8_C(0x03));
    REQUIRE(psg->tone_period[0] == 50 && psg->tone_elapsed[0] == 100,
            "a period write reset elapsed phase instead of applying its new threshold");
    psg->divider_phase = 15;
    cv_psg_advance_tick(machine);
    REQUIRE(psg->tone_elapsed[0] == 0 && psg->tone_output[0] == 1,
            "a lowered period threshold was not applied on the next divider edge");

    cv_psg_reset(machine);
    cv_psg_write(machine, UINT8_C(0x84));
    cv_psg_write(machine, UINT8_C(0x03));
    for (channel = 0; channel < 831; ++channel) cv_psg_advance_tick(machine);
    REQUIRE(psg->divider_phase == 15 && psg->tone_elapsed[0] == 51 &&
                psg->tone_output[0] == 0,
            "period-52 tone toggled before its independently timed edge 832");
    cv_psg_advance_tick(machine);
    REQUIRE(psg->divider_phase == 0 && psg->tone_elapsed[0] == 0 &&
                psg->tone_output[0] == 1,
            "period-52 tone did not toggle at its independently timed edge 832");
    for (channel = 0; channel < 831; ++channel) cv_psg_advance_tick(machine);
    REQUIRE(psg->tone_elapsed[0] == 51 && psg->tone_output[0] == 1,
            "period-52 tone did not retain its high half-period through edge 1663");
    cv_psg_advance_tick(machine);
    REQUIRE(psg->tone_elapsed[0] == 0 && psg->tone_output[0] == 0,
            "period-52 tone did not toggle at its independently timed edge 1664");

    psg->ready_busy_edges = 5;
    cv_psg_write(machine, UINT8_C(0x90));
    REQUIRE(psg->ready_busy_edges == UINT8_C(32),
            "a distinct accepted write while busy did not restart its 32-edge interval");
    cv_machine_destroy(machine);
    return 1;
}

/*
 * Noise cross-check (SND-01), recorded without any change to src/psg.c.
 * Public sources: the TI SN76489 datasheet states an XOR feedback, a clear on
 * every noise-control write, lock-up protection and the shift rates N/512,
 * N/1024, N/2048 or tone-generator 3, but gives no register width, taps or
 * seed. The SMS Power SN76489 page describes the ColecoVision variant as a
 * 15-bit register, tapped bits 0 and 1, reset leaving only the highest bit
 * set; the core matches that model. The one-shift start-up phase is an open
 * unknown: SMS Power's sample code reads the output after the shift (one
 * shift earlier than the frozen strings) while MAME's SN76489A constants,
 * simulated locally, give one shift later; neither is measured on silicon.
 * No PCM golden changes because of noise (SND-03).
 */
static const char sega16_periodic_bits[] = "00000000000000010000000000000001";
static const char sega16_white_bits[] = "00000000000000010000000000001001";
static const char taps_0_3_white_bits[] = "00000000000000100000000000100100";
static const char tandy_taps_0_4_white_bits[] = "00000000000000100000000001000100";

/* Independent reference written from the SMS Power description, not from src/psg.c. */
static void reference_noise_bits(unsigned int width, unsigned int tap_a, unsigned int tap_b,
                                 uint32_t seed, int white, int after_shift, char *out) {
    uint32_t reg = seed;
    size_t index;
    for (index = 0; index < 32; ++index) {
        uint32_t feedback = (reg >> tap_a) & 1U;
        if (white) feedback ^= (reg >> tap_b) & 1U;
        if (!after_shift) out[index] = (char)('0' + (int)(reg & 1U));
        reg = (reg >> 1) | (feedback << (width - 1U));
        if (after_shift) out[index] = (char)('0' + (int)(reg & 1U));
    }
    out[32] = '\0';
}

static int check_reference_noise_model(const char *periodic_bits, const char *white_bits) {
    char model[33];
    char shifted[33];
    size_t index;
    int white;

    for (white = 0; white < 2; ++white) {
        const char *frozen = white ? white_bits : periodic_bits;
        reference_noise_bits(15, 0, 1, UINT32_C(0x4000), white, 0, model);
        REQUIRE(strcmp(model, frozen) == 0,
                "reference noise model disagreed with the frozen noise string");
        reference_noise_bits(15, 0, 1, UINT32_C(0x4000), white, 1, shifted);
        for (index = 0; index < 31; ++index) {
            REQUIRE(shifted[index] == frozen[index + 1],
                    "after-shift noise phase is not the frozen string moved one position");
        }
    }
    reference_noise_bits(16, 0, 3, UINT32_C(0x8000), 0, 0, model);
    REQUIRE(strcmp(model, sega16_periodic_bits) == 0 && strcmp(model, periodic_bits) != 0,
            "Sega 16-bit periodic variant string changed or equals the frozen string");
    reference_noise_bits(16, 0, 3, UINT32_C(0x8000), 1, 0, model);
    REQUIRE(strcmp(model, sega16_white_bits) == 0 && strcmp(model, white_bits) != 0,
            "Sega 16-bit white variant string changed or equals the frozen string");
    reference_noise_bits(15, 0, 3, UINT32_C(0x4000), 1, 0, model);
    REQUIRE(strcmp(model, taps_0_3_white_bits) == 0 && strcmp(model, white_bits) != 0,
            "15-bit taps 0/3 variant string changed or equals the frozen string");
    reference_noise_bits(15, 0, 4, UINT32_C(0x4000), 1, 0, model);
    REQUIRE(strcmp(model, tandy_taps_0_4_white_bits) == 0 && strcmp(model, white_bits) != 0,
            "Tandy taps 0/4 variant string changed or equals the frozen string");
    return 1;
}

static int test_noise_vectors_and_rates(void) {
    static const char periodic_bits[] = "00000000000000100000000000000100";
    static const char white_bits[] = "00000000000000100000000000001100";
    static const uint16_t input_periods[3] = {512, 1024, 2048};
    cv_machine *machine = create_machine();
    size_t mode;
    size_t step;

    REQUIRE(machine != NULL, "could not create noise-vector machine");
    if (!check_reference_noise_model(periodic_bits, white_bits)) return 0;
    for (mode = 0; mode < 3; ++mode) {
        cv_psg_reset(machine);
        cv_psg_write(machine, (uint8_t)(UINT8_C(0xE0) | (uint8_t)mode));
        for (step = 0; step < (size_t)(input_periods[mode] - 1); ++step) {
            cv_psg_advance_tick(machine);
        }
        REQUIRE(machine->psg.noise_elapsed == input_periods[mode] - 1 &&
                    machine->psg.noise_lfsr == UINT16_C(0x4000),
                "fixed-rate noise shifted before its selected input-clock divisor");
        cv_psg_advance_tick(machine);
        REQUIRE(machine->psg.noise_elapsed == 0 &&
                    machine->psg.noise_lfsr == UINT16_C(0x2000),
                "fixed-rate noise did not shift at exactly 512/1024/2048 input edges");
    }

    for (mode = 0; mode < 2; ++mode) {
        const char *expected = mode == 0 ? periodic_bits : white_bits;
        const uint8_t control = mode == 0 ? UINT8_C(0xE0) : UINT8_C(0xE4);
        cv_psg_reset(machine);
        cv_psg_write(machine, control);
        for (step = 0; step < 32; ++step) {
            size_t edge;
            for (edge = 0; edge < 512; ++edge) cv_psg_advance_tick(machine);
            if (machine->psg.noise_output != (uint8_t)(expected[step] - '0')) {
                fprintf(stderr, "noise vector mode %zu bit %zu expected %c actual %u\n",
                        mode, step, expected[step],
                        (unsigned int)machine->psg.noise_output);
                return fail("literal periodic or white-noise bit sequence differed");
            }
        }
    }

    cv_psg_reset(machine);
    machine->psg.tone_period[2] = 2;
    machine->psg.tone_elapsed[2] = 1;
    machine->psg.divider_phase = 7;
    cv_psg_write(machine, UINT8_C(0xE3));
    REQUIRE(machine->psg.tone_elapsed[2] == 1 && machine->psg.divider_phase == 7 &&
                machine->psg.noise_lfsr == UINT16_C(0x4000),
            "tone-three noise programming changed tone phase or failed to restart noise");
    machine->psg.tone_elapsed[2] = 1;
    machine->psg.divider_phase = 15;
    cv_psg_advance_tick(machine);
    REQUIRE(machine->psg.tone_output[2] == 1 &&
                machine->psg.noise_lfsr == UINT16_C(0x2000) &&
                machine->psg.noise_elapsed == 0,
            "tone-three noise mode did not shift on the existing phase's rising edge");
    machine->psg.tone_elapsed[2] = 1;
    machine->psg.divider_phase = 15;
    cv_psg_advance_tick(machine);
    REQUIRE(machine->psg.tone_output[2] == 0 &&
                machine->psg.noise_lfsr == UINT16_C(0x2000),
            "tone-three noise mode shifted on a falling edge");
    cv_machine_destroy(machine);
    return 1;
}

static int test_public_pcm_noise_vectors(void) {
    static const char periodic_bits[] = "00000000000000100000000000000100";
    static const char white_bits[] = "00000000000000100000000000001100";
    static const uint8_t controls[2] = {UINT8_C(0xE0), UINT8_C(0xE4)};
    static const char *const vectors[2] = {periodic_bits, white_bits};
    const uint64_t ticks = UINT64_C(16600);
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    int16_t *samples = (int16_t *)malloc(
        (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*samples));
    size_t mode;

    REQUIRE(cartridge != NULL && samples != NULL,
            "could not allocate public PCM noise-vector test storage");
    cartridge[0] = UINT8_C(0x76); /* Keep execution bounded while devices advance. */
    for (mode = 0; mode < 2; ++mode) {
        cv_machine *machine = make_machine(cartridge);
        cv_advance_result advanced;
        cv_audio_block_info info;
        size_t index;
        unsigned int highest_shift = 0;

        noise_level_bits = vectors[mode];
        REQUIRE(machine != NULL, "could not create public PCM noise-vector machine");
        cv_psg_write(machine, controls[mode]);
        cv_psg_write(machine, UINT8_C(0xF0)); /* Noise volume register, attenuation zero. */
        REQUIRE(cv_machine_advance(machine, ticks, &advanced) == CV_STATUS_OK &&
                    advanced.ticks_advanced == ticks,
                "machine refused the bounded public PCM noise-vector advance");
        REQUIRE(cv_machine_copy_audio_block(machine, samples,
                                            CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                            &info) == CV_STATUS_OK &&
                    info.sample_rate_hz == CV_AUDIO_SAMPLE_RATE_HZ &&
                    info.format == CV_AUDIO_FORMAT_S16_MONO &&
                    info.sample_count == (uint32_t)(ticks * UINT64_C(48000) /
                                                    UINT64_C(3579545)) &&
                    info.first_sample_index == 0 && info.guest_tick_begin == 0 &&
                    info.guest_tick_end == ticks,
                "public noise PCM metadata did not match independent sample arithmetic");

        for (index = 0; index < info.sample_count; ++index) {
            const uint64_t sample_number = (uint64_t)index + UINT64_C(1);
            const uint64_t sample_tick =
                (sample_number * UINT64_C(3579545) + UINT64_C(47999)) /
                UINT64_C(48000);
            const unsigned int shift_count = (unsigned int)(sample_tick / UINT64_C(512));
            const int16_t expected = literal_average((uint64_t)index, noise_level);

            if (shift_count > highest_shift) highest_shift = shift_count;
            if (samples[index] != expected) {
                fprintf(stderr,
                        "public PCM noise mode %zu sample %zu (tick %llu, shift %u) expected %d actual %d\n",
                        mode, index, (unsigned long long)sample_tick, shift_count,
                        (int)expected, (int)samples[index]);
                cv_machine_destroy(machine);
                free(samples);
                free(cartridge);
                return fail("literal noise bits did not match indexed public PCM samples");
            }
        }
        if (highest_shift < 32U) {
            cv_machine_destroy(machine);
            free(samples);
            free(cartridge);
            return fail("public PCM did not expose all 32 literal noise shift outputs");
        }
        cv_machine_destroy(machine);
    }
    free(samples);
    free(cartridge);
    return 1;
}

static int test_gain_table_and_zero_period(void) {
    static const int16_t expected_gain[16] = {
        4096, 3254, 2584, 2053, 1631, 1295, 1029, 817,
        649, 516, 410, 325, 258, 205, 163, 0
    };
    cv_machine *machine = create_machine();
    size_t attenuation;
    uint32_t edge;

    REQUIRE(machine != NULL, "could not create gain-table machine");
    cv_psg_reset(machine);
    REQUIRE(cv_psg_mix(machine) == 0,
            "all-muted PSG output was not exact zero");
    for (attenuation = 0; attenuation < 16; ++attenuation) {
        cv_psg_reset(machine);
        machine->psg.attenuation[0] = (uint8_t)attenuation;
        REQUIRE(cv_psg_mix(machine) == -expected_gain[attenuation],
                "low tone phase did not match an independent literal Q12 attenuation");
        machine->psg.tone_output[0] = 1;
        REQUIRE(cv_psg_mix(machine) == expected_gain[attenuation],
                "high tone phase did not match an independent literal Q12 attenuation");
    }

    cv_psg_reset(machine);
    for (attenuation = 0; attenuation < 4; ++attenuation) {
        machine->psg.attenuation[attenuation] = 0;
    }
    REQUIRE(cv_psg_mix(machine) == -16384,
            "four low-phase channels did not sum to the safe negative mix bound");
    machine->psg.tone_output[0] = 1;
    machine->psg.tone_output[1] = 1;
    machine->psg.tone_output[2] = 1;
    machine->psg.noise_output = 1;
    REQUIRE(cv_psg_mix(machine) == 16384,
            "four high-phase channels did not sum to the safe positive mix bound");

    cv_psg_reset(machine);
    cv_psg_write(machine, UINT8_C(0x90));
    for (edge = 0; edge < UINT32_C(16383); ++edge) cv_psg_advance_tick(machine);
    REQUIRE(machine->psg.tone_output[0] == 0,
            "zero period toggled before the declared effective period 1024");
    cv_psg_advance_tick(machine);
    REQUIRE(machine->psg.tone_output[0] == 1,
            "zero period did not toggle at exactly 1024 /16 divider edges");
    cv_machine_destroy(machine);
    return 1;
}

static int test_public_pcm_samples_and_bounds(void) {
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *machine = NULL;
    cv_audio_block_info info;
    cv_audio_block_info info_before;
    cv_advance_result advanced;
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    int16_t samples_before[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    uint64_t guest_ticks_before;
    uint32_t block_count_before;
    uint32_t sample_phase_before;
    size_t index;

    REQUIRE(cartridge != NULL, "could not allocate literal PCM test cartridge");
    cartridge[0] = UINT8_C(0x76); /* HALT; PSG/VDP time continues after CPU halt. */
    machine = make_machine(cartridge);
    REQUIRE(machine != NULL, "could not create literal PCM test machine");
    memset(&info, 0xA5, sizeof(info));
    memcpy(&info_before, &info, sizeof(info));
    memset(samples, 0x5A, sizeof(samples));
    memcpy(samples_before, samples, sizeof(samples));
    REQUIRE(cv_machine_copy_audio_block(machine, samples, 1, &info) ==
                CV_STATUS_AUDIO_NOT_READY &&
                memcmp(&info, &info_before, sizeof(info)) == 0 &&
                memcmp(samples, samples_before, sizeof(samples)) == 0,
            "unavailable PCM changed caller-owned output memory");

    cv_psg_write(machine, UINT8_C(0x84));
    cv_psg_write(machine, UINT8_C(0x03));
    cv_psg_write(machine, UINT8_C(0x90));
    REQUIRE(cv_machine_advance(machine, UINT64_C(74), &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == UINT64_C(74),
            "machine did not publish the initial short PCM block");
    memset(&info, 0xA5, sizeof(info));
    REQUIRE(cv_machine_copy_audio_block(machine, NULL, 0, &info) == CV_STATUS_OK &&
                info.sample_rate_hz == CV_AUDIO_SAMPLE_RATE_HZ &&
                info.format == CV_AUDIO_FORMAT_S16_MONO && info.sample_count == 0 &&
                info.reserved == 0 && info.first_sample_index == 0 &&
                info.guest_tick_begin == 0 && info.guest_tick_end == UINT64_C(74),
            "valid empty PCM was not distinguished from unavailable output");
    REQUIRE(memcmp(samples, samples_before, sizeof(samples)) == 0,
            "empty PCM copy wrote into the caller sample buffer");

    REQUIRE(cv_machine_advance(machine, 1, &advanced) == CV_STATUS_OK,
            "machine refused the first rational PCM sample boundary");
    memset(samples, 0x5A, sizeof(samples));
    REQUIRE(cv_machine_copy_audio_block(machine, samples,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &info) ==
                CV_STATUS_OK &&
                info.sample_count == 1 && info.first_sample_index == 0 &&
                info.guest_tick_begin == UINT64_C(74) &&
                info.guest_tick_end == UINT64_C(75) && samples[0] == -4096 &&
                ((uint8_t *)samples)[sizeof(samples[0])] == UINT8_C(0x5A),
            "first PCM sample endpoint, literal tone or exact copied extent was wrong");

    REQUIRE(cv_machine_advance(machine, UINT64_C(895), &advanced) == CV_STATUS_OK,
            "machine refused the literal tone endpoint interval");
    memset(samples, 0x5A, sizeof(samples));
    REQUIRE(cv_machine_copy_audio_block(machine, samples,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &info) ==
                CV_STATUS_OK && info.sample_count == 12 &&
                info.first_sample_index == 1 && info.guest_tick_begin == UINT64_C(75) &&
                info.guest_tick_end == UINT64_C(970),
            "PCM block metadata did not describe its exact rational sample interval");
    for (index = 0; index < 12; ++index) {
        /* Block index 10 covers ticks 822..895, 10 low then 64 high. */
        const int16_t expected =
            literal_average((uint64_t)index + UINT64_C(1), period_52_level);
        REQUIRE(expected == (index < 10 ? -4096 : index == 10 ? 2988 : 4096),
                "the literal period-52 rule lost its hand-worked anchors");
        if (samples[index] != expected) {
            fprintf(stderr, "PCM literal sample %zu expected %d actual %d\n",
                    index, (int)expected, (int)samples[index]);
            return fail("period-52 sample did not match the independently timed tone oracle");
        }
    }
    REQUIRE(((uint8_t *)samples)[12 * sizeof(samples[0])] == UINT8_C(0x5A),
            "copied PCM overwrote excess caller capacity");

    guest_ticks_before = machine->guest_ticks;
    block_count_before = machine->psg.block_sample_count;
    sample_phase_before = machine->psg.sample_phase;
    machine->psg.sample_index = UINT64_MAX;
    machine->psg.sample_phase = UINT32_C(3579544);
    memset(&advanced, 0xA5, sizeof(advanced));
    {
        uint8_t result_before[sizeof(advanced)];
        memcpy(result_before, &advanced, sizeof(advanced));
        REQUIRE(cv_machine_advance(machine, 1, &advanced) == CV_STATUS_TIME_OVERFLOW &&
                    memcmp(&advanced, result_before, sizeof(advanced)) == 0 &&
                    machine->guest_ticks == guest_ticks_before &&
                    machine->psg.block_sample_count == block_count_before &&
                    machine->psg.sample_index == UINT64_MAX &&
                    machine->psg.sample_phase == UINT32_C(3579544),
                "sample-index overflow mutated the live session or caller result");
    }
    memset(samples, 0x5A, sizeof(samples));
    REQUIRE(cv_machine_copy_audio_block(machine, samples,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &info) ==
                CV_STATUS_OK && info.sample_count == 12 && info.first_sample_index == 1 &&
                samples[0] == -4096 && samples[10] == 2988,
            "sample-index overflow replaced the previously successful audio block");

    free(cartridge);
    cv_machine_destroy(machine);
    return 1;
}

static int test_worst_phase_sample_capacity(void) {
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *machine = NULL;
    cv_advance_result advanced;
    cv_audio_block_info info;
    int16_t *samples = (int16_t *)malloc(
        (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*samples));

    REQUIRE(cartridge != NULL && samples != NULL,
            "could not allocate worst-phase PCM test storage");
    cartridge[0] = UINT8_C(0x76);
    machine = make_machine(cartridge);
    REQUIRE(machine != NULL, "could not create worst-phase PCM test machine");
    machine->psg.sample_phase = UINT32_C(3579544);
    REQUIRE(cv_machine_advance(machine, CV_MAX_ADVANCE_TICKS, &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == CV_MAX_ADVANCE_TICKS,
            "machine refused the maximum legal advance from a worst-case sample phase");
    REQUIRE(cv_machine_copy_audio_block(machine, samples,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &info) ==
                CV_STATUS_OK && info.sample_count == CV_AUDIO_MAX_SAMPLES_PER_ADVANCE &&
                info.first_sample_index == 0 && info.guest_tick_begin == 0 &&
                info.guest_tick_end == CV_MAX_ADVANCE_TICKS,
            "worst-phase maximum advance exceeded or failed to fill the fixed PCM capacity");
    free(samples);
    free(cartridge);
    cv_machine_destroy(machine);
    return 1;
}

int main(void) {
    if (!test_real_cpu_psg_ready_red_probe()) return 1;
    if (!test_independent_wait_outlives_psg_ready()) return 1;
    if (!test_register_protocol_and_phase()) return 1;
    if (!test_noise_vectors_and_rates()) return 1;
    if (!test_public_pcm_noise_vectors()) return 1;
    if (!test_gain_table_and_zero_period()) return 1;
    if (!test_public_pcm_samples_and_bounds()) return 1;
    if (!test_averaged_guest_write_anchors()) return 1;
    if (!test_averaged_transitions_and_splits()) return 1;
    if (!test_worst_phase_sample_capacity()) return 1;
    puts("EVIDENCE psg.contract:passed");
    return 0;
}
