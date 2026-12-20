# Face fonts

All text on the clock and RouterDebian faces uses Terminus bitmap fonts
converted to u8g2 ASCII (32-127) fonts from terminus-font 4.49.1:

| File | Source PCF | Use |
| --- | --- | --- |
| `u8g2_font_terminus12_tr.c` | `ter-x12n.pcf.gz` | labels, time header, pps, totals, system grid, telemetry |
| `u8g2_font_terminus18_tr.c` | `ter-x18n.pcf.gz` | clock time-scale values, WAN RX/TX rates |
| `u8g2_font_terminus64b_tr.c` | `ter-x32b.pcf.gz`, 2x pixel-scaled | clock main time, low-battery screen title |

Regenerate them from the installed Terminus PCF files:

```sh
make -C u8g2/tools/font/bdfconv
pcf2bdf -o /tmp/ter-x12n.bdf /usr/share/fonts/misc/ter-x12n.pcf.gz
u8g2/tools/font/bdfconv/bdfconv -f 1 -b 0 -m '32-127' /tmp/ter-x12n.bdf \
  -n u8g2_font_terminus12_tr -o common/fonts/u8g2_font_terminus12_tr.c
pcf2bdf -o /tmp/ter-18.bdf /usr/share/fonts/misc/ter-x18n.pcf.gz
u8g2/tools/font/bdfconv/bdfconv -f 1 -b 0 -m '32-127' /tmp/ter-18.bdf \
  -n u8g2_font_terminus18_tr -o common/fonts/u8g2_font_terminus18_tr.c
pcf2bdf -o /tmp/ter-32b.bdf /usr/share/fonts/misc/ter-x32b.pcf.gz
python3 common/fonts/scale_bdf_2x.py /tmp/ter-32b.bdf /tmp/ter-64b.bdf
u8g2/tools/font/bdfconv/bdfconv -f 1 -b 0 -m '32-127' /tmp/ter-64b.bdf \
  -n u8g2_font_terminus64b_tr -o common/fonts/u8g2_font_terminus64b_tr.c
```

`scale_bdf_2x.py` doubles every bitmap pixel and advance width of the
32 bold font so the clock time keeps the original large size; the other
font sizes come directly from the PCF files.

The fonts are licensed under the SIL Open Font License 1.1 with Reserved
Font Name "Terminus Font"; see `LICENSE.terminus-font` in this directory.
