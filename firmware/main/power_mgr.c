#include "power_mgr.h"
#include "audio_mgr.h"
#include "display.h"
#include "model.h"
#include "sensors.h"
#include "sntp_mgr.h"
#include "storage_mgr.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "power";

#define SLEEP_MAGIC 0x4C4F5742u            /* "LOWB" */
#define PA_GPIO     GPIO_NUM_46            /* speaker amplifier enable, active high */
#define KEY_GPIO    GPIO_NUM_18            /* wake button; BOOT (GPIO0) is a strapping pin */

/* Survive deep sleep; cleared by a power-on reset. */
static RTC_DATA_ATTR uint32_t s_sleep_magic;
static RTC_DATA_ATTR uint32_t s_check_s;
static RTC_DATA_ATTR uint32_t s_test_wakes;  /* low-test: wakes that stay asleep regardless */
static RTC_DATA_ATTR float s_divider;       /* last config ratio; 0 before the first config */
static RTC_DATA_ATTR char s_since[48];   /* sized for the compiler's format check */

static uint32_t s_wake_causes;   /* bitmap of esp_sleep_wakeup_cause_t */
static int s_low_count;
static bool s_last_valid, s_shutting;
static float s_last_v;

/* Average of a few readings, so one noisy sample cannot decide. */
static bool read_battery(float *volts)
{
    float sum = 0;
    for (int i = 0; i < 8; ++i) {
        float v;
        if (!sensors_read_batt_v(&v)) return false;
        sum += v;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    *volts = sum / 8;
    return true;
}

static bool low_reading(bool valid, float volts)
{
    return valid && volts >= POWER_PLAUSIBLE_V && volts < POWER_LOW_ENTER_V;
}

static void enter_sleep(void)
{
    s_sleep_magic = SLEEP_MAGIC;
    /* Keep the amplifier off; the panel pins are held by the display. */
    gpio_set_direction(PA_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(PA_GPIO, 0);
    gpio_hold_en(PA_GPIO);
    gpio_deep_sleep_hold_en();
    esp_sleep_enable_timer_wakeup((uint64_t)s_check_s * 1000000ULL);
    esp_sleep_enable_ext1_wakeup_io(1ULL << KEY_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
    ESP_LOGW(TAG, "deep sleep; next check in %lu s or on KEY", (unsigned long)s_check_s);
    esp_deep_sleep_start();
}

static int check_minutes(void)
{
    int minutes = (int)((s_check_s + 30) / 60);
    return minutes < 1 ? 1 : minutes;
}

static void show_and_sleep(float volts)
{
    if (display_start()) display_show_low_battery(volts, check_minutes(), s_since);
    enter_sleep();
}

void power_mgr_boot_check(void)
{
    s_wake_causes = esp_sleep_get_wakeup_causes();
    bool asleep = s_sleep_magic == SLEEP_MAGIC &&
                  (s_wake_causes & (BIT(ESP_SLEEP_WAKEUP_TIMER) | BIT(ESP_SLEEP_WAKEUP_EXT1)));
    s_sleep_magic = 0;
    gpio_hold_dis(PA_GPIO);
    /* Wake checks run before config loads: reuse the calibrated ratio. */
    if (s_divider >= POWER_DIVIDER_MIN && s_divider <= POWER_DIVIDER_MAX) sensors_set_batt_divider(s_divider);
    float volts;
    bool valid = read_battery(&volts);
    if (asleep) {
        bool forced = s_test_wakes > 0;
        if (forced) s_test_wakes--;
        /* A failed ADC must not keep the device asleep for good. */
        if (forced || (valid && volts < POWER_LOW_RESUME_V)) {
            ESP_LOGW(TAG, "battery %.2f V: staying in low-battery sleep%s", valid ? volts : 0.0f,
                     forced ? " (test)" : "");
            show_and_sleep(valid ? volts : -1);
        }
        if (valid) ESP_LOGI(TAG, "battery %.2f V: resuming from low-battery sleep", volts);
        else ESP_LOGW(TAG, "battery unreadable: resuming from low-battery sleep");
    } else if (low_reading(valid, volts)) {
        /* Booting into Wi-Fi on an exhausted cell would only brown out. */
        ESP_LOGW(TAG, "battery %.2f V at boot: low-battery sleep", volts);
        s_check_s = POWER_CHECK_S;
        s_test_wakes = 0;
        s_since[0] = 0;
        show_and_sleep(volts);
    }
    gpio_deep_sleep_hold_dis();
    s_test_wakes = 0;
}

static void format_since(void)
{
    s_since[0] = 0;
    sntp_mgr_status_t s = sntp_mgr_status();
    if (!s.time_valid) return;
    tz_rule_t tz;
    model_tz_get(&tz, NULL);
    time_t local = (time_t)(s.unix_sec + (int64_t)tz_rule_offset_minutes(&tz, s.unix_sec, NULL) * 60);
    struct tm tm;
    gmtime_r(&local, &tm);
    snprintf(s_since, sizeof s_since, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
             tm.tm_mday, tm.tm_hour, tm.tm_min);
}

static void shutdown_task(void *arg)
{
    (void)arg;
    format_since();
    audio_mgr_stop();
    for (int i = 0; i < 30 && audio_mgr_owner() != AUDIO_OWNER_NONE; ++i) vTaskDelay(pdMS_TO_TICKS(100));
    esp_wifi_stop();
    if (!storage_mgr_shutdown(10000)) ESP_LOGW(TAG, "storage not released cleanly; sleeping anyway");
    float volts;
    if (!read_battery(&volts)) volts = s_last_valid ? s_last_v : -1;
    display_show_low_battery(volts, check_minutes(), s_since);
    enter_sleep();
}

static void start_shutdown(uint32_t check_s, uint32_t test_wakes)
{
    if (s_shutting) return;
    s_shutting = true;
    s_check_s = check_s;
    s_test_wakes = test_wakes;
    if (xTaskCreate(shutdown_task, "power", 4096, NULL, 6, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot start the low-battery shutdown");
        s_shutting = false;
    }
}

void power_mgr_note_battery(bool valid, float volts)
{
    s_last_valid = valid;
    if (valid) s_last_v = volts;
    if (s_shutting) return;
    s_low_count = low_reading(valid, volts) ? s_low_count + 1 : 0;
    if (s_low_count >= POWER_LOW_SAMPLES) {
        ESP_LOGW(TAG, "battery %.2f V below %.2f V for %d s: low-battery sleep", volts,
                 POWER_LOW_ENTER_V, POWER_LOW_SAMPLES);
        start_shutdown(POWER_CHECK_S, 0);
    }
}

void power_mgr_set_battery_divider(float ratio)
{
    s_divider = ratio;
    sensors_set_batt_divider(ratio);
}

bool power_mgr_calibrate(float measured_v, power_calibration_t *out)
{
    double sum = 0;
    int n = 0;
    for (int i = 0; i < 256; ++i) {
        int raw, mv;
        if (sensors_read_batt_raw(&raw, &mv)) { sum += mv; ++n; }
        if (i % 32 == 31) vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!n || sum <= 0) return false;
    out->pin_mv = sum / n;
    out->samples = n;
    out->ratio = measured_v * 1000.0 / out->pin_mv;
    out->current_ratio = sensors_batt_divider();
    return true;
}

/* power calibrate <volts>: the ratio that makes the reading match a meter. */
static int calibrate(const char *text, FILE *out)
{
    char *end;
    float measured = strtof(text, &end);
    if (*end || measured < POWER_MEASURE_MIN || measured > POWER_MEASURE_MAX) {
        fprintf(out, "usage: power calibrate <measured battery volts, 2.5-4.5>\n");
        return 1;
    }
    power_calibration_t c;
    if (!power_mgr_calibrate(measured, &c)) { fprintf(out, "battery ADC unavailable\n"); return 1; }
    fprintf(out, "pin %.1f mV (mean of %d); old ratio %.3f reads %.3f V\n", c.pin_mv, c.samples,
            c.current_ratio, c.current_ratio * c.pin_mv / 1000.0);
    if (c.ratio < POWER_DIVIDER_MIN || c.ratio > POWER_DIVIDER_MAX) {
        fprintf(out, "ratio %.3f is outside %.1f-%.1f: check the meter reading\n", c.ratio,
                POWER_DIVIDER_MIN, POWER_DIVIDER_MAX);
        return 1;
    }
    sensors_set_batt_divider((float)c.ratio);   /* until the next config reload or reboot */
    fprintf(out, "ratio %.3f applied until reboot. To keep it, add to a new config version:\n"
                 "  \"battery_divider\": %.3f\n", c.ratio, c.ratio);
    return 0;
}

static const char *wake_name(uint32_t causes)
{
    if (causes & BIT(ESP_SLEEP_WAKEUP_EXT1)) return "KEY wake from low-battery sleep";
    if (causes & BIT(ESP_SLEEP_WAKEUP_TIMER)) return "timer wake from low-battery sleep";
    return causes & ~BIT(ESP_SLEEP_WAKEUP_UNDEFINED) ? "other wake" : "reset";
}

int power_mgr_command(int argc, char **argv, FILE *out)
{
    const char *op = argc > 1 ? argv[1] : "status";
    if (!strcmp(op, "status") && argc <= 2) {
        float volts;
        if (read_battery(&volts)) fprintf(out, "battery:   %.2f V\n", volts);
        else fprintf(out, "battery:   n/a (ADC failed)\n");
        fprintf(out, "low:       %d/%d consecutive readings below %.2f V\n", s_low_count,
                POWER_LOW_SAMPLES, POWER_LOW_ENTER_V);
        fprintf(out, "resume at: %.2f V; readings below %.2f V are ignored\n", POWER_LOW_RESUME_V,
                POWER_PLAUSIBLE_V);
        fprintf(out, "divider:   %.3f%s\n", sensors_batt_divider(),
                sensors_batt_divider() == POWER_DIVIDER_DEFAULT ? " (nominal)" : "");
        fprintf(out, "boot:      %s\n", wake_name(s_wake_causes));
        return 0;
    }
    if (!strcmp(op, "calibrate") && argc == 3) return calibrate(argv[2], out);
    if (!strcmp(op, "low-test") && argc <= 4) {
        long seconds = argc > 2 ? strtol(argv[2], NULL, 10) : 60;
        long wakes = argc > 3 ? strtol(argv[3], NULL, 10) : 0;
        if (seconds < 20 || seconds > 3600 || wakes < 0 || wakes > 10) {
            fprintf(out, "usage: power low-test [20-3600 s] [0-10 wakes that stay asleep]\n");
            return 1;
        }
        fprintf(out, "entering low-battery sleep for %ld s checks; press KEY to check early\n", seconds);
        start_shutdown((uint32_t)seconds, (uint32_t)wakes);
        return 0;
    }
    fprintf(out, "usage: power [status] | calibrate <volts> | low-test [seconds] [wakes]\n");
    return 1;
}
