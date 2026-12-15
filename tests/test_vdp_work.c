#include "internal.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "work contract failure: %s\n", (message)); \
            result = 0; \
            goto cleanup; \
        } \
    } while (0)

enum {
    CV_WORK_MANIFEST_MAX_BYTES = 65536,
    CV_WORK_FIELD_TICKS = 59736
};

typedef struct work_case {
    uint8_t registers[8];
    uint8_t vram[CV_VDP_VRAM_SIZE];
    uint64_t sat_scans;
    uint64_t sprite_pattern_bytes;
    uint64_t occupancy_tests;
    uint64_t background_samples;
    uint64_t composite_slots;
    uint64_t total;
} work_case;

/* Bounded JSON scanning. The manifest is checked-in evidence, but it is still
   parsed as untrusted input: every read stays inside the 64 KiB buffer. */
static const char *json_skip_ws(const char *p, const char *end) {
    while (p < end) {
        const char c = *p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            ++p;
            continue;
        }
        break;
    }
    return p;
}

static const char *json_skip_string(const char *p, const char *end) {
    if (p >= end || *p != '"') return NULL;
    ++p;
    while (p < end) {
        if (*p == '\\') {
            if (p + 1 >= end) return NULL;
            p += 2;
            continue;
        }
        if (*p == '"') return p + 1;
        ++p;
    }
    return NULL;
}

static const char *json_skip_value(const char *p, const char *end) {
    p = json_skip_ws(p, end);
    if (p >= end) return NULL;
    if (*p == '"') return json_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        int in_string = 0;
        while (p < end) {
            const char c = *p;
            if (in_string) {
                if (c == '\\') {
                    if (p + 1 >= end) return NULL;
                    p += 2;
                    continue;
                }
                if (c == '"') in_string = 0;
            } else if (c == '"') {
                in_string = 1;
            } else if (c == '{' || c == '[') {
                ++depth;
            } else if (c == '}' || c == ']') {
                --depth;
                if (depth == 0) return p + 1;
            }
            ++p;
        }
        return NULL;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
        ++p;
    }
    return p;
}

typedef struct json_iter {
    const char *cursor;
    const char *end;
} json_iter;

static int json_iter_init(json_iter *it, const char *begin, const char *end) {
    if (begin >= end || *begin != '{') return 0;
    it->cursor = begin + 1;
    it->end = end;
    return 1;
}

/* Returns 1 for an entry, 0 at the closing brace, -1 on malformed input. */
static int json_iter_next(json_iter *it, const char **key_begin, size_t *key_length,
                          const char **value_begin, const char **value_end) {
    const char *p = json_skip_ws(it->cursor, it->end);
    const char *key_start;
    const char *key_stop;
    const char *value_start;
    const char *value_stop;
    if (p >= it->end) return -1;
    if (*p == '}') {
        it->cursor = p;
        return 0;
    }
    if (*p != '"') return -1;
    key_start = p + 1;
    key_stop = json_skip_string(p, it->end);
    if (key_stop == NULL) return -1;
    *key_begin = key_start;
    *key_length = (size_t)(key_stop - 1 - key_start);
    p = json_skip_ws(key_stop, it->end);
    if (p >= it->end || *p != ':') return -1;
    ++p;
    value_start = json_skip_ws(p, it->end);
    if (value_start >= it->end) return -1;
    value_stop = json_skip_value(value_start, it->end);
    if (value_stop == NULL) return -1;
    *value_begin = value_start;
    *value_end = value_stop;
    p = json_skip_ws(value_stop, it->end);
    if (p < it->end && *p == ',') {
        it->cursor = p + 1;
    } else if (p < it->end && *p == '}') {
        it->cursor = p;
    } else {
        return -1;
    }
    return 1;
}

static int key_equals(const char *key, size_t length, const char *name) {
    const size_t name_length = strlen(name);
    return length == name_length && memcmp(key, name, length) == 0;
}

static int json_object_get(const char *begin, const char *end, const char *key,
                           const char **value_begin, const char **value_end) {
    json_iter it;
    const char *key_begin;
    const char *value_start;
    const char *value_stop;
    size_t key_length;
    int status;
    if (!json_iter_init(&it, begin, end)) return 0;
    while ((status = json_iter_next(&it, &key_begin, &key_length,
                                    &value_start, &value_stop)) == 1) {
        if (key_equals(key_begin, key_length, key)) {
            *value_begin = value_start;
            *value_end = value_stop;
            return 1;
        }
    }
    return 0;
}

static int json_root(const char *bytes, size_t length,
                     const char **begin, const char **end) {
    const char *start = json_skip_ws(bytes, bytes + length);
    const char *stop;
    if (start >= bytes + length || *start != '{') return 0;
    stop = json_skip_value(start, bytes + length);
    if (stop == NULL) return 0;
    *begin = start;
    *end = stop;
    return 1;
}

static int json_string_contents(const char *begin, const char *end,
                                const char **contents, size_t *length) {
    if (begin >= end || *begin != '"' || *(end - 1) != '"' || end - begin < 2) return 0;
    if (memchr(begin + 1, '\\', (size_t)(end - begin - 2)) != NULL) return 0;
    *contents = begin + 1;
    *length = (size_t)(end - begin - 2);
    return 1;
}

static int parse_u64(const char *begin, const char *end, uint64_t *out) {
    uint64_t value = 0;
    const char *p;
    if (begin >= end) return 0;
    for (p = begin; p < end; ++p) {
        unsigned digit;
        if (*p < '0' || *p > '9') return 0;
        digit = (unsigned)(*p - '0');
        if (value > (UINT64_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    *out = value;
    return 1;
}

static int parse_hex(const char *begin, size_t length, unsigned *out) {
    unsigned value = 0;
    size_t index;
    if (length == 0 || length > 8) return 0;
    for (index = 0; index < length; ++index) {
        const char c = begin[index];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (unsigned)(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F') digit = (unsigned)(c - 'A') + 10;
        else return 0;
        value = value * 16 + digit;
    }
    *out = value;
    return 1;
}

static int parse_registers(const char *begin, const char *end, uint8_t out[8]) {
    json_iter it;
    const char *key_begin;
    const char *value_begin;
    const char *value_end;
    size_t key_length;
    unsigned seen = 0;
    int status;
    memset(out, 0, 8);
    if (!json_iter_init(&it, begin, end)) return 0;
    while ((status = json_iter_next(&it, &key_begin, &key_length,
                                    &value_begin, &value_end)) == 1) {
        uint64_t value;
        unsigned index;
        if (key_length != 2 || key_begin[0] != 'r' ||
            key_begin[1] < '0' || key_begin[1] > '7') {
            return 0;
        }
        index = (unsigned)(key_begin[1] - '0');
        if ((seen & (1u << index)) != 0) return 0;
        seen |= 1u << index;
        if (!parse_u64(value_begin, value_end, &value) || value > UINT8_MAX) return 0;
        out[index] = (uint8_t)value;
    }
    return status == 0 && seen == UINT8_C(0xFF);
}

static int parse_vram_writes(const char *begin, const char *end,
                             uint8_t vram[CV_VDP_VRAM_SIZE]) {
    json_iter it;
    const char *key_begin;
    const char *value_begin;
    const char *value_end;
    const char *contents;
    size_t key_length;
    size_t contents_length;
    int status;
    memset(vram, 0, CV_VDP_VRAM_SIZE);
    if (!json_iter_init(&it, begin, end)) return 0;
    while ((status = json_iter_next(&it, &key_begin, &key_length,
                                    &value_begin, &value_end)) == 1) {
        unsigned address;
        unsigned value;
        if (key_length != 4) return 0;
        if (!parse_hex(key_begin, key_length, &address) ||
            address >= CV_VDP_VRAM_SIZE) {
            return 0;
        }
        if (!json_string_contents(value_begin, value_end, &contents, &contents_length)) {
            return 0;
        }
        if (contents_length != 2) return 0;
        if (!parse_hex(contents, contents_length, &value) || value > UINT8_MAX) return 0;
        vram[address] = (uint8_t)value;
    }
    return status == 0;
}

static int parse_counters(const char *begin, const char *end, work_case *out) {
    json_iter it;
    const char *key_begin;
    const char *value_begin;
    const char *value_end;
    size_t key_length;
    unsigned seen = 0;
    int status;
    if (!json_iter_init(&it, begin, end)) return 0;
    while ((status = json_iter_next(&it, &key_begin, &key_length,
                                    &value_begin, &value_end)) == 1) {
        uint64_t value;
        unsigned bit;
        if (!parse_u64(value_begin, value_end, &value)) return 0;
        if (key_equals(key_begin, key_length, "sat_scans")) {
            bit = 0;
            out->sat_scans = value;
        } else if (key_equals(key_begin, key_length, "sprite_pattern_bytes")) {
            bit = 1;
            out->sprite_pattern_bytes = value;
        } else if (key_equals(key_begin, key_length, "occupancy_tests")) {
            bit = 2;
            out->occupancy_tests = value;
        } else if (key_equals(key_begin, key_length, "background_samples")) {
            bit = 3;
            out->background_samples = value;
        } else if (key_equals(key_begin, key_length, "composite_slots")) {
            bit = 4;
            out->composite_slots = value;
        } else {
            return 0;
        }
        if ((seen & (1u << bit)) != 0) return 0;
        seen |= 1u << bit;
    }
    return status == 0 && seen == 0x1Fu;
}

static int parse_work_case(const char *bytes, size_t length, const char *case_name,
                           work_case *out) {
    const char *root_begin;
    const char *root_end;
    const char *cases_begin;
    const char *cases_end;
    const char *case_begin;
    const char *case_end;
    const char *registers_begin;
    const char *registers_end;
    const char *vram_begin;
    const char *vram_end;
    const char *counters_begin;
    const char *counters_end;
    const char *total_begin;
    const char *total_end;
    if (!json_root(bytes, length, &root_begin, &root_end)) return 0;
    if (!json_object_get(root_begin, root_end, "cases", &cases_begin, &cases_end)) return 0;
    if (!json_object_get(cases_begin, cases_end, case_name, &case_begin, &case_end)) return 0;
    memset(out, 0, sizeof(*out));
    if (!json_object_get(case_begin, case_end, "registers", &registers_begin, &registers_end)) return 0;
    if (!json_object_get(case_begin, case_end, "vram_writes", &vram_begin, &vram_end)) return 0;
    if (!json_object_get(case_begin, case_end, "counters", &counters_begin, &counters_end)) return 0;
    if (!json_object_get(case_begin, case_end, "total", &total_begin, &total_end)) return 0;
    if (!parse_registers(registers_begin, registers_end, out->registers)) return 0;
    if (!parse_vram_writes(vram_begin, vram_end, out->vram)) return 0;
    if (!parse_counters(counters_begin, counters_end, out)) return 0;
    if (!parse_u64(total_begin, total_end, &out->total)) return 0;
    return 1;
}

static int parse_naive(const char *bytes, size_t length, work_case *out) {
    const char *root_begin;
    const char *root_end;
    const char *naive_begin;
    const char *naive_end;
    const char *counters_begin;
    const char *counters_end;
    const char *total_begin;
    const char *total_end;
    if (!json_root(bytes, length, &root_begin, &root_end)) return 0;
    if (!json_object_get(root_begin, root_end, "naive", &naive_begin, &naive_end)) return 0;
    if (!json_object_get(naive_begin, naive_end, "counters", &counters_begin, &counters_end)) return 0;
    if (!json_object_get(naive_begin, naive_end, "total", &total_begin, &total_end)) return 0;
    memset(out, 0, sizeof(*out));
    if (!parse_counters(counters_begin, counters_end, out)) return 0;
    if (!parse_u64(total_begin, total_end, &out->total)) return 0;
    return 1;
}

static int parse_naive_margin(const char *bytes, size_t length, uint64_t *out) {
    const char *root_begin;
    const char *root_end;
    const char *value_begin;
    const char *value_end;
    if (!json_root(bytes, length, &root_begin, &root_end)) return 0;
    if (!json_object_get(root_begin, root_end, "naive_margin", &value_begin, &value_end)) return 0;
    return parse_u64(value_begin, value_end, out);
}

static int read_manifest(const char *path, char **out_bytes, size_t *out_length) {
    FILE *file;
    char *bytes;
    size_t length;
    int trailing;
    int close_status;
    *out_bytes = NULL;
    *out_length = 0;
    file = fopen(path, "rb");
    if (file == NULL) return 0;
    bytes = (char *)malloc(CV_WORK_MANIFEST_MAX_BYTES + 1);
    if (bytes == NULL) {
        fclose(file);
        return 0;
    }
    length = fread(bytes, 1, CV_WORK_MANIFEST_MAX_BYTES + 1, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (trailing != EOF || close_status != 0 || length == 0 ||
        length > CV_WORK_MANIFEST_MAX_BYTES) {
        free(bytes);
        return 0;
    }
    bytes[length] = '\0';
    *out_bytes = bytes;
    *out_length = length;
    return 1;
}

static int make_machine(cv_machine **out) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    *out = NULL;
    return cv_machine_create(&config, out) == CV_STATUS_OK && *out != NULL;
}

static int advance_exact(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    return cv_machine_advance(machine, ticks, &result) == CV_STATUS_OK &&
           result.ticks_advanced == ticks &&
           result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED;
}

static int run_case(const work_case *expected) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    cv_status status;

    REQUIRE(blank != NULL, "could not allocate the blank flat cartridge");
    REQUIRE(make_machine(&machine), "could not create the work-gate machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load the blank flat cartridge");
    memcpy(machine->vdp.registers, expected->registers, sizeof(machine->vdp.registers));
    memcpy(machine->vdp.vram, expected->vram, sizeof(machine->vdp.vram));
    REQUIRE(advance_exact(machine, (uint64_t)CV_WORK_FIELD_TICKS),
            "work-gate field did not complete");
    REQUIRE(machine->vdp.work.sat_scans == expected->sat_scans,
            "sat_scans differs from the frozen manifest");
    REQUIRE(machine->vdp.work.sprite_pattern_bytes == expected->sprite_pattern_bytes,
            "sprite_pattern_bytes differs from the frozen manifest");
    REQUIRE(machine->vdp.work.occupancy_tests == expected->occupancy_tests,
            "occupancy_tests differs from the frozen manifest");
    REQUIRE(machine->vdp.work.background_samples == expected->background_samples,
            "background_samples differs from the frozen manifest");
    REQUIRE(machine->vdp.work.composite_slots == expected->composite_slots,
            "composite_slots differs from the frozen manifest");
    REQUIRE(cv_vdp_work_total(&machine->vdp.work) == expected->total,
            "total differs from the frozen manifest");

    memset(pixels, UINT8_C(0xA5), sizeof(pixels));
    memset(&info, UINT8_C(0x5C), sizeof(info));
    status = cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info);
    REQUIRE(status == CV_STATUS_OK,
            "a supported work case did not publish a frame");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int run_normal(const char *path) {
    int result = 1;
    char *bytes = NULL;
    size_t length = 0;
    work_case normal;
    work_case display_off;
    work_case terminator;
    work_case text;
    work_case multicolor;

    REQUIRE(read_manifest(path, &bytes, &length),
            "could not read the frozen work manifest");
    REQUIRE(parse_work_case(bytes, length, "normal", &normal),
            "could not parse the normal work case");
    REQUIRE(parse_work_case(bytes, length, "display_off", &display_off),
            "could not parse the display-off work case");
    REQUIRE(parse_work_case(bytes, length, "terminator", &terminator),
            "could not parse the terminator work case");
    REQUIRE(parse_work_case(bytes, length, "text", &text),
            "could not parse the text work case");
    REQUIRE(parse_work_case(bytes, length, "multicolor", &multicolor),
            "could not parse the multicolor work case");
    REQUIRE(run_case(&normal), "the normal work case failed");
    REQUIRE(run_case(&display_off), "the display-off work case failed");
    REQUIRE(run_case(&terminator), "the terminator work case failed");
    REQUIRE(run_case(&text), "the text work case failed");
    REQUIRE(run_case(&multicolor), "the multicolor work case failed");

cleanup:
    free(bytes);
    return result;
}

static int run_naive(const char *path) {
    int result = 1;
    char *bytes = NULL;
    size_t length = 0;
    work_case normal;
    work_case naive;
    uint64_t margin = 0;
    uint64_t total;
    uint64_t attributed;
    cv_machine *machine = NULL;
    uint8_t *blank = NULL;

    REQUIRE(read_manifest(path, &bytes, &length),
            "could not read the frozen work manifest");
    REQUIRE(parse_work_case(bytes, length, "normal", &normal),
            "could not parse the normal work case");
    REQUIRE(parse_naive(bytes, length, &naive),
            "could not parse the naive control");
    REQUIRE(parse_naive_margin(bytes, length, &margin),
            "could not parse the naive margin");

    blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    REQUIRE(blank != NULL, "could not allocate the blank flat cartridge");
    REQUIRE(make_machine(&machine), "could not create the naive-control machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load the blank flat cartridge");
    memcpy(machine->vdp.registers, normal.registers, sizeof(machine->vdp.registers));
    memcpy(machine->vdp.vram, normal.vram, sizeof(machine->vdp.vram));
    cv_test_set_naive_sprite_scan(machine, true);
    REQUIRE(advance_exact(machine, (uint64_t)CV_WORK_FIELD_TICKS),
            "naive-control field did not complete");
    total = cv_vdp_work_total(&machine->vdp.work);
    REQUIRE(machine->vdp.work.sat_scans == naive.sat_scans,
            "naive sat_scans differs from the frozen manifest");
    REQUIRE(machine->vdp.work.sprite_pattern_bytes == naive.sprite_pattern_bytes,
            "naive sprite_pattern_bytes differs from the frozen manifest");
    REQUIRE(machine->vdp.work.occupancy_tests == naive.occupancy_tests,
            "naive occupancy_tests differs from the frozen manifest");
    REQUIRE(machine->vdp.work.background_samples == normal.background_samples,
            "naive background_samples differs from the normal frozen value");
    REQUIRE(machine->vdp.work.composite_slots == normal.composite_slots,
            "naive composite_slots differs from the normal frozen value");
    REQUIRE(total == naive.total,
            "naive total differs from the frozen manifest");
    attributed = naive.total - naive.background_samples - naive.composite_slots;
    REQUIRE(machine->vdp.work.sat_scans == attributed,
            "the entire naive excess is not attributed to SAT scans");
    REQUIRE(normal.total != 0, "the normal total must be non-zero");
    REQUIRE(margin <= UINT64_MAX / normal.total,
            "the naive margin multiplication overflows");
    REQUIRE(naive.total >= margin * normal.total,
            "the naive total does not clear the frozen margin");
    /* Work-only control: the seam skips the per-line SAT prepass and scans at
       every active display pixel instead. This gate asserts counters only and
       never refusal. */

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    free(bytes);
    return result;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s normal|naive <sprite-stress-manifest>\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (strcmp(argv[1], "normal") == 0) {
        if (!run_normal(argv[2])) return EXIT_FAILURE;
        puts("EVIDENCE vdp.work:passed");
        return EXIT_SUCCESS;
    }
    if (strcmp(argv[1], "naive") == 0) {
        if (!run_naive(argv[2])) return EXIT_FAILURE;
        puts("EVIDENCE vdp.work_naive:passed");
        return EXIT_SUCCESS;
    }
    fprintf(stderr, "unknown work-gate mode: %s\n", argv[1]);
    return EXIT_FAILURE;
}
