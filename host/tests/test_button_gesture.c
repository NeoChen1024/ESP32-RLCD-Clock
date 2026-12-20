#include "button_gesture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static button_gesture_event_t poll(button_gesture_t *state, int64_t ms, bool b0, bool b1)
{
    bool down[BUTTON_GESTURE_COUNT] = {b0, b1};
    return button_gesture_poll(state, down, ms);
}

int main(void)
{
    button_gesture_t state;
    memset(&state, 0, sizeof state);

    /* Short press: debounce needs two low samples, short fires on release. */
    button_gesture_event_t e = poll(&state, 100, true, false);
    assert(e.short_mask == 0 && e.long_mask == 0);
    e = poll(&state, 200, true, false);
    assert(e.short_mask == 0 && e.long_mask == 0);
    e = poll(&state, 300, false, false);
    assert(e.short_mask == 1 && e.long_mask == 0);
    e = poll(&state, 400, false, false);
    assert(e.short_mask == 0 && e.long_mask == 0);

    /* Long press: fires once at the threshold; release emits no short press. */
    memset(&state, 0, sizeof state);
    e = poll(&state, 100, false, true);
    e = poll(&state, 200, false, true);  /* debounced at 200 ms */
    e = poll(&state, 1199, false, true);
    assert(e.long_mask == 0 && e.short_mask == 0);
    e = poll(&state, 1200, false, true);
    assert(e.long_mask == 2 && e.short_mask == 0);
    e = poll(&state, 1400, false, true);
    assert(e.long_mask == 0 && e.short_mask == 0);
    e = poll(&state, 1500, false, false);
    assert(e.short_mask == 0 && e.long_mask == 0);

    /* Release just before the threshold is a short press. */
    memset(&state, 0, sizeof state);
    e = poll(&state, 100, true, false);
    e = poll(&state, 200, true, false);
    e = poll(&state, 1199, false, false);
    assert(e.short_mask == 1 && e.long_mask == 0);

    /* A single low sample is bounce and is ignored. */
    memset(&state, 0, sizeof state);
    e = poll(&state, 100, true, false);
    e = poll(&state, 200, false, false);
    assert(e.short_mask == 0 && e.long_mask == 0);

    /* Both buttons are independent; simultaneous long presses report both. */
    memset(&state, 0, sizeof state);
    e = poll(&state, 100, true, true);
    e = poll(&state, 200, true, true);
    e = poll(&state, 1200, true, true);
    assert(e.long_mask == 3 && e.short_mask == 0);
    e = poll(&state, 1300, false, true);
    assert(e.long_mask == 0 && e.short_mask == 0);
    e = poll(&state, 1400, false, false);
    assert(e.short_mask == 0 && e.long_mask == 0);

    puts("button debounce, short release and long-press threshold OK");
    return 0;
}
