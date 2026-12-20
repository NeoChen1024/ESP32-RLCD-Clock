#ifndef RLCD_BUTTON_GESTURE_H
#define RLCD_BUTTON_GESTURE_H

#include <stdbool.h>
#include <stdint.h>

/* Two board buttons (BOOT, KEY), active low. Poll every 100 ms. */
#define BUTTON_GESTURE_COUNT 2U
#define BUTTON_PRESS_DEBOUNCE_SAMPLES 2U
#define BUTTON_LONG_PRESS_MS 1000

typedef struct {
    uint8_t low[BUTTON_GESTURE_COUNT];
    bool held[BUTTON_GESTURE_COUNT];
    bool long_sent[BUTTON_GESTURE_COUNT];
    int64_t press_ms[BUTTON_GESTURE_COUNT];
} button_gesture_t;

typedef struct {
    unsigned short_mask;  /* pressed and released before the long-press threshold */
    unsigned long_mask;   /* held for at least BUTTON_LONG_PRESS_MS (reported once) */
} button_gesture_event_t;

/*
 * Feed the current pressed state of both buttons and a monotonic millisecond
 * timestamp. A press is accepted after two consecutive low samples. If it is
 * released before BUTTON_LONG_PRESS_MS, short_mask reports it on release; if
 * held to the threshold, long_mask reports it once and no short press follows
 * on release. Holding longer does not repeat.
 */
button_gesture_event_t button_gesture_poll(button_gesture_t *state,
                                           bool down[BUTTON_GESTURE_COUNT],
                                           int64_t now_ms);

#endif
