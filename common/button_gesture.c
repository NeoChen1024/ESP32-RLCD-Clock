#include "button_gesture.h"

button_gesture_event_t button_gesture_poll(button_gesture_t *state,
                                           bool down[BUTTON_GESTURE_COUNT],
                                           int64_t now_ms)
{
    button_gesture_event_t event = {0};
    for (unsigned i = 0; i < BUTTON_GESTURE_COUNT; ++i) {
        if (!down[i]) {
            if (state->held[i] && !state->long_sent[i])
                event.short_mask |= 1U << i;
            state->low[i] = 0;
            state->held[i] = false;
            state->long_sent[i] = false;
            continue;
        }
        if (state->low[i] < BUTTON_PRESS_DEBOUNCE_SAMPLES) {
            state->low[i]++;
            if (state->low[i] == BUTTON_PRESS_DEBOUNCE_SAMPLES) {
                state->held[i] = true;
                state->long_sent[i] = false;
                state->press_ms[i] = now_ms;
            }
        }
        if (state->held[i] && !state->long_sent[i] &&
            now_ms - state->press_ms[i] >= BUTTON_LONG_PRESS_MS) {
            state->long_sent[i] = true;
            event.long_mask |= 1U << i;
        }
    }
    return event;
}
