#ifndef KATMED_BOARD_ORIENTATION_H
#define KATMED_BOARD_ORIENTATION_H
#include "katmed_types.h"
/* The sampler targets 100 ms. Allow jitter and one missed poll. */
#define BOARD_ORIENTATION_MAX_GAP_MS 250u
/* QMI8658A: ±4g, 8192 counts/g. State belongs to the existing sampler. */
typedef struct {
    Orientation candidate, accepted;
    uint64_t since_ms, last_sample_ms;
    bool pending, valid;
} BoardOrientationPolicy;
/* Flat, implausible or failed samples withdraw the current decision. Keep
 * the last accepted angle for reference while a new stable pose is found. */
bool board_orientation_update(BoardOrientationPolicy *state, bool sample_ok,
    int16_t x, int16_t y, int16_t z, uint64_t now_ms);
#endif
