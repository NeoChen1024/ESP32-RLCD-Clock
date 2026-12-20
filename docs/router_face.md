# RouterDebian dashboard face

The router face is a second 400×300 face for a RouterDebian dashboard
instance. It reads the dashboard's `/events` Server-Sent Events stream and
shows the newest snapshot. The dashboard sends one snapshot for each of its
sampling intervals (1 s by default), and the face redraws once per
wall-clock second.

The face is selected by config (`face`) or by the RAM-only `face` CLI
command. Both faces share the same framebuffer, fonts and snapshot export
path ([architecture](architecture.md#shared-code)).

## Configuration

| Key | Meaning |
| --- | --- |
| `face` | `clock` (default) or `router` |
| `dashboard_url` | Dashboard base URL, `http://host[:port]`; empty or absent disables the stream |

`dashboard_url` accepts letters, digits, `.` and `-` in the host name and an
optional port; a trailing `/` is removed. The stream path `/events` is added
by the device. HTTPS is not supported.

Config reloads apply both keys. The CLI commands are:

- `face [clock|router|reset]` — show or set the face; the override lasts
  until reset or reboot.
- `router [status]` — URL, connection state, snapshot age, host name and
  the last error.
- Long-press BOOT (GPIO0) or KEY (GPIO18) for one second — toggle the face;
  like `face`, this is a RAM-only override until reset or reboot and does
  not write flash. A short press still stops any playback.

The stream connects only while Wi-Fi is connected. It asks for
`Accept-Encoding: gzip` and decompresses the dashboard's gzip stream (one
gzip header, then a sync-flushed deflate part for each snapshot; there is no
gzip trailer). If the response is not `Content-Encoding: gzip`, the raw event
stream is read unchanged. It reconnects with a 1–15 s backoff after a close
or error, and immediately after a config change. The dashboard samples only
while a client is connected, so the stream keeps it live and a disconnected
display does not burn router CPU.

## Snapshot data

The device reads the dashboard contract v1 envelope. Only the sections that
fit the face are parsed:

- `wan` — RX/TX bit rates and packet rates, byte totals, and whether an
  interface is missing or has no rate this sample.
- `system` — total CPU use, 1-minute load average, memory and swap use, root
  filesystem use, highest temperature, uptime and conntrack count.
- `interfaces` — count of up interfaces and total count.
- `frr` (collector) — BGP peers established / total.
- `wireguard` (collector) — peers with a handshake within 180 s of the
  snapshot / total.
- `vrrp` — VRRP instances in master state / total.

The parser follows the contract rules:

- an absent section is shown as absent;
- a section with a `schema` greater than 1 is ignored;
- unknown sections and unknown members are ignored;
- a null value is shown as `--` instead of zero;
- when the `wan` `interval_ms` is null, the rates wait for the next sample.

The WAN history keeps the newest 300 samples in RAM (about five minutes at
1 Hz) and is not persisted. The face header shows `LIVE`, `OFFLINE` with
the snapshot age, or the connection error. An invalid snapshot never
replaces the last good one.

## Face layout rules

The face follows the same stability rules as the reference web page:

- row 1 shows the host name left (clipped to 30 characters / 180 px) and the
  right-aligned local time `AD YYYY/MM/DD [WEEKDAY] HH:MM:SS±HH:MM`; when the
  time state is INVALID, the time fields are masked;
- WAN RX/TX rates use the shared Terminus 18 bitmap font; every other value
  and label uses Terminus 12, leaving most vertical space to the WAN graph;
- row 2 has five fixed columns with 27 px gaps: four telemetry fields sized to
  the widest value (12x12 monochrome icon plus a right-justified value) and an
  86 px link-state field with a 12x12 state icon plus left-aligned text:
  thermometer + SHTC3 temperature, droplet + RH, Wi-Fi arcs + RSSI in dBm,
  battery + voltage, then the link state (`LIVE` = pulse, `LIVE Ns` = clock,
  `OFFLINE` / `OFFLINE Ns` = broken link); there is no vertical separator;
- WAN uses three fixed columns per line: rate, packet rate and byte total;
  the system block uses a four-column, three-row mono grid: CPU, load, memory
  and router temperature (`RTMP`); uptime, conntrack, swap and root
  filesystem; BGP, WireGuard, VRRP and interface up count;
- every changing value has its own fixed cell and a fixed right edge, and
  numbers are right-aligned so their last digit keeps its place;
- labels and cells keep their positions when a value changes; unknown or
  absent values show `--` in the reserved cell instead of moving the layout;
- a cell is sized for the widest possible value (for example `99.9 Mbit/s`,
  `999.9 Mpps`, `1234.56`, `999d 23h`, `16384.0 PiB`), checked with a
  worst-case snapshot in the host simulator;
- all data is shown by default; nothing hides down interfaces or zero
  counters.

## Host simulator

```sh
host/build/rlcd_host --face router --router-url http://192.0.2.1:8180
host/build/rlcd_host --face router --router-url http://192.0.2.1:8180 --router-wait 5 --png /tmp/router.png
host/build/rlcd_host --face router --router-json /tmp/snapshot.json --png /tmp/router.png
```

`--router-url` runs the same live `/events` client as the firmware in the
host process: HTTP SSE, optional gzip, reconnects and a 300-sample WAN
history. In headless mode `--router-wait SECONDS` collects that much history
before the image; without it the image waits for the first snapshot (up to
5 seconds). `--router-json` accepts one snapshot JSON document, or an SSE /
JSON-lines capture whose lines are snapshots, for offline layout tests.
Press `F` in the window to toggle between the clock and router faces.
