#ifndef COLECOLOCO_TEST_STATE_SUPPORT_H
#define COLECOLOCO_TEST_STATE_SUPPORT_H

#include "internal.h"

#include <stddef.h>
#include <stdint.h>

#if !defined(COLECO_ENABLE_TEST_SEAMS)
#error "tests/state_support.h is a test-only seam and requires COLECO_ENABLE_TEST_SEAMS"
#endif

/* Exact encoded size: magic, schema version, field count, payload length and
   guest ticks, then a little-endian length and value bytes per listed field. */
size_t cv_state_required_size(void);

/* Writes the whole state when capacity is sufficient. A short buffer returns
   CV_STATUS_BUFFER_TOO_SMALL without writing the buffer or out_len. */
cv_status cv_state_export(const cv_machine *machine, uint8_t *buffer,
                          size_t capacity, size_t *out_len);

/* Validates the whole buffer into a temporary state and commits only after
   success. Null machine or buffer returns CV_STATUS_INVALID_ARGUMENT; any
   malformed content returns CV_STATUS_CONTENT_INVALID. The live machine is
   byte-identical on every refusal. */
cv_status cv_state_import(cv_machine *machine, const uint8_t *buffer, size_t length);

/* Compares only the listed VDP fields, never struct padding. Guest ticks are
   compared separately by callers. */
int cv_state_compare(const cv_machine *left, const cv_machine *right);

#endif
