# Power

The face shows the battery voltage on the telemetry line (`[bat] 3.91V`,
or `n/a` when the ADC read fails). There is no separate low-battery marker
on the face; below the threshold the device switches to a low-battery
screen and sleeps. The implementation is `firmware/main/power_mgr.c`; board
facts are in [hardware notes](hardware_notes.md#power-path).

## Low-battery sleep

| Parameter | Value |
| --- | --- |
| Enter | 30 consecutive one-second readings in [2.50 V, 3.10 V) |
| Ignored | Readings below 2.50 V (not a plausible cell) and failed reads; either resets the count |
| Resume | 3.40 V or more at a wake check |
| Wake checks | Every 10 minutes, or on KEY (GPIO18) |

The 30-second run filters short dips, for example under audio load. Each
frame's reading reaches `power_mgr_note_battery()` from the display task.

When the battery stays low, a separate task:

1. records the local time as "since" when time is valid;
2. stops playback and waits for the codec to close, which disables the
   amplifier;
3. stops Wi-Fi;
4. takes the storage mutex, releases audio files and unmounts SD and
   internal flash, keeping the mutex until the chip sleeps;
5. draws the LOW BATTERY screen with the voltage, switches the ST7305 to
   its low-power mode (command `0x39`) and keeps the framebuffer locked;
6. holds the panel pins and the amplifier enable (GPIO46, low) and enters
   deep sleep.

The board's power switch is a push-button latch with no GPIO control, so
the firmware cannot cut its own supply. In deep sleep the 3.3 V rail still
feeds the panel, RTC, SHTC3, codec and SD card; all firmware tasks have
stopped.

## Wake checks

A deep-sleep wake is a reboot. `power_mgr_boot_check()` runs after
`sensors_start()` and before Wi-Fi, storage or audio start:

- In low-battery sleep, a reading of 3.40 V or more, or a failed ADC read,
  boots normally. Otherwise it redraws the screen with the new voltage and
  sleeps again. The S3 resets digital pins on wake, so every check redraws
  rather than trusting the panel's state.
- On any other boot, a plausible reading below 3.10 V goes straight to
  low-battery sleep, so an exhausted cell never starts Wi-Fi.

Wake uses KEY only: BOOT (GPIO0) is a strapping pin. Events do not ring
while the device sleeps, and missed `once` events expire as usual after
the next boot ([events](events.md#once-events)). The PCF85063A keeps time
on the 3.3 V rail, so a resumed boot is normally RTC-seeded
([time](time.md#rtc)).

## Calibration

The cell reaches GPIO4 through a 200 k/100 k divider (nominal ratio 3), and
the ADC uses ADC1 channel 3 at 12 dB with curve-fitting calibration, as in
the vendor example. Resistor tolerance and ADC error still leave each board
a few percent off, so the effective ratio is a config key. Measure the cell
with a meter, then either:

- enter the reading under Battery on the [settings page](storage.md#settings-page),
  calculate and save, or
- run `power calibrate <volts>`. It averages 256 readings, prints the ratio
  that matches the meter and applies it until the next reboot or config
  reload. Add the printed `"battery_divider": <ratio>` to a new config
  version ([storage](storage.md#configuration-versions)).

The ratio must be 2.7–3.3. Config reloads apply it; low-battery wake
checks run before config loads, so the last ratio is kept in RTC memory
across deep sleep. A cold boot uses the nominal ratio for its first check.

Without a cell, USB power feeds the battery node from the charger; the
reading then moves around 4.1 V and never triggers low-battery sleep.

## Diagnostics and testing

- `power` (CLI) shows the averaged voltage, the low-reading count, the
  thresholds, the divider ratio and whether this boot was a low-battery
  wake. `sensor` adds the raw ADC count and calibrated pin voltage.
- `power low-test [seconds] [wakes]` runs the same shutdown with a
  20–3600 s check interval. The first `wakes` checks stay asleep whatever
  the voltage, which exercises the redraw path; after that a charged
  battery resumes.
- `rlcd_host --low-battery 3.05` renders the low-battery screen in the
  simulator.
