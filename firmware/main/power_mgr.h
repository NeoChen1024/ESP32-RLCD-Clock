#ifndef RLCD_POWER_MGR_H
#define RLCD_POWER_MGR_H
#include <stdbool.h>
#include <stdio.h>

/*
 * Low-battery protection (docs/power.md). Below 3.10 V for 30 consecutive
 * one-second readings, the device stops audio, Wi-Fi and storage, shows the
 * LOW BATTERY screen with the panel in its low-power mode, and deep-sleeps.
 * It wakes every 10 minutes or on KEY, redraws the voltage, and boots
 * normally once the battery reads 3.40 V or more.
 */

#define POWER_LOW_ENTER_V   3.10f
#define POWER_LOW_RESUME_V  3.40f
#define POWER_PLAUSIBLE_V   2.50f   /* lower readings are not a battery */
/* Meter readings accepted by calibration (CLI and /config/battery). */
#define POWER_MEASURE_MIN   2.50f
#define POWER_MEASURE_MAX   4.50f
#define POWER_LOW_SAMPLES   30
#define POWER_CHECK_S       600

/* Call right after sensors_start(), before anything else starts. Returns
 * only if the device should boot normally; otherwise it redraws the
 * low-battery screen and sleeps again. */
void power_mgr_boot_check(void);
/* Feed each frame's battery reading (display task, 1 Hz). */
void power_mgr_note_battery(bool valid, float volts);
/* Effective battery divider ratio: 3 nominal (200 k / 100 k); the
 * "battery_divider" config key calibrates one board. */
#define POWER_DIVIDER_DEFAULT 3.0f
#define POWER_DIVIDER_MIN     2.7f
#define POWER_DIVIDER_MAX     3.3f
/* Config reloads apply the selected (or default) ratio. */
void power_mgr_set_battery_divider(float ratio);
typedef struct {
    double pin_mv;        /* mean calibrated ADC pin voltage */
    int samples;
    double ratio;         /* measured / pin voltage */
    float current_ratio;  /* the ratio in use */
} power_calibration_t;
/* Average the ADC and derive the ratio for a meter reading; applies nothing.
 * false: ADC unavailable. The caller checks the ratio range. */
bool power_mgr_calibrate(float measured_v, power_calibration_t *out);
/* CLI: power [status] | calibrate <volts> | low-test [seconds] [wakes] */
int power_mgr_command(int argc, char **argv, FILE *out);
#endif
