#include "sdl3_backend.h"
#include "render_faces.h"
#include "render_router.h"
#include "router_model.h"
#include "time_model.h"
#include "display_geometry.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
int main(int argc, char **argv)
{
    u8g2_t g;
    sdl3_backend_setup_u8g2(&g);
    u8g2_InitDisplay(&g);
    clock_model_t m = {.sync = SYNC_BOOT_UNS, .temp_c = 28.4f, .rh_pct = 61,
                       .batt_v = 3.91f, .temp_humi_valid = true, .batt_valid = true,
                       .tz_offset_min = 480, .tai_minus_utc_s = TAI_MINUS_UTC_BUILTIN_S};
    uint8_t first[DISP_W * BUF_H / 8];
    render_face(&g, &m);
    memcpy(first, u8g2_GetBufferPtr(&g), sizeof first);
    m.unix_ms = 1782055035000LL;
    render_face(&g, &m);
    /* Unsafe output must not leak any plausible date/time/ISO/GPS/MJD. */
    assert(!memcmp(first, u8g2_GetBufferPtr(&g), sizeof first));
    if (argc > 1) {
        u8g2_SendBuffer(&g);
        assert(sdl3_backend_save_png(argv[1]));
    }
    m.time_valid = true;
    render_face(&g, &m);
    assert(memcmp(first, u8g2_GetBufferPtr(&g), sizeof first));
    memcpy(first, u8g2_GetBufferPtr(&g), sizeof first);
    m.temp_humi_valid = false;
    m.batt_valid = false;
    render_face(&g, &m);
    assert(memcmp(first, u8g2_GetBufferPtr(&g), sizeof first));
    memcpy(first, u8g2_GetBufferPtr(&g), sizeof first);
    /* Invalid raw values must not leak into the rendered telemetry. */
    m.temp_c = -999.0f; m.rh_pct = 999.0f; m.batt_v = 0.0f;
    render_face(&g, &m);
    assert(!memcmp(first, u8g2_GetBufferPtr(&g), sizeof first));
    puts("untrusted civil/UTC/ISO/MJD/GPS fields are masked");

    /* Leap markers: nothing for a current table, '*' and LEAP EXP when it
     * has expired, "leap bi" for the built-in value. */
    uint8_t current[sizeof first], expired[sizeof first];
    m.leap = LEAP_TABLE_CURRENT;
    render_face(&g, &m);
    memcpy(current, u8g2_GetBufferPtr(&g), sizeof current);
    m.leap = LEAP_TABLE_EXPIRED;
    render_face(&g, &m);
    memcpy(expired, u8g2_GetBufferPtr(&g), sizeof expired);
    assert(memcmp(current, expired, sizeof current));
    m.leap = LEAP_BUILTIN;
    render_face(&g, &m);
    assert(memcmp(current, u8g2_GetBufferPtr(&g), sizeof current));
    assert(memcmp(expired, u8g2_GetBufferPtr(&g), sizeof expired));
    /* Expiry is not judged without valid time. */
    m.time_valid = false;
    m.leap = LEAP_TABLE_CURRENT;
    render_face(&g, &m);
    memcpy(current, u8g2_GetBufferPtr(&g), sizeof current);
    m.leap = LEAP_TABLE_EXPIRED;
    render_face(&g, &m);
    assert(!memcmp(current, u8g2_GetBufferPtr(&g), sizeof current));
    puts("leap markers follow the table state");

    /* The low-battery screen shows the voltage, or n/a without a reading. */
    render_low_battery(&g, 3.05f, 10, "2026-10-04 09:34");
    memcpy(current, u8g2_GetBufferPtr(&g), sizeof current);
    render_low_battery(&g, 3.06f, 10, "2026-10-04 09:34");
    assert(memcmp(current, u8g2_GetBufferPtr(&g), sizeof current));
    render_low_battery(&g, -1, 10, "");
    assert(memcmp(current, u8g2_GetBufferPtr(&g), sizeof current));
    puts("low-battery screen renders the voltage");

    /* Router face: data and link state must affect the buffer, and an
     * invalid snapshot must not leak stale values. */
    router_view_t rv;
    memset(&rv, 0, sizeof rv);
    router_snapshot_init(&rv.snapshot);
    clock_model_t router_clock = m;
    render_router_face(&g, &rv, &router_clock);
    uint8_t no_data[DISP_W * BUF_H / 8];
    memcpy(no_data, u8g2_GetBufferPtr(&g), sizeof no_data);
    rv.snapshot.host[0] = 'x';   /* invalid snapshot: hidden */
    render_router_face(&g, &rv, &router_clock);
    assert(!memcmp(no_data, u8g2_GetBufferPtr(&g), sizeof no_data));

    rv.snapshot.valid = true;
    strcpy(rv.snapshot.host, "router");
    rv.snapshot.has_wan = true;
    rv.snapshot.wan_rated = true;
    rv.snapshot.wan_rx_bps = 150000000;
    rv.snapshot.wan_tx_bps = 42000000;
    rv.snapshot.wan_rx_pps = 1234;
    rv.snapshot.wan_tx_pps = 321;
    rv.snapshot.has_system = true;
    rv.snapshot.cpu_valid = true;
    rv.snapshot.cpu_percent = 23;
    rv.snapshot.load_valid = true;
    rv.snapshot.load[0] = 0.42; rv.snapshot.load[1] = 0.37; rv.snapshot.load[2] = 0.31;
    rv.snapshot.mem_valid = true;
    rv.snapshot.mem_total_kib = 16777216;
    rv.snapshot.mem_avail_kib = 13631488;
    rv.snapshot.swap_valid = true;
    rv.snapshot.swap_total_kib = 4194304;
    rv.snapshot.swap_free_kib = 2097152;
    rv.snapshot.rootfs_valid = true;
    rv.snapshot.rootfs_total_bytes = 1099511627776.0;
    rv.snapshot.rootfs_available_bytes = 824633720832.0;
    rv.snapshot.temp_valid = true;
    rv.snapshot.temp_max_c = 52.5;
    rv.snapshot.uptime_valid = true;
    rv.snapshot.uptime_s = 90061;
    rv.snapshot.conntrack_valid = true;
    rv.snapshot.conntrack_count = 2412;
    rv.snapshot.conntrack_max = 262144;
    rv.snapshot.has_interfaces = true;
    rv.snapshot.if_total = 8; rv.snapshot.if_up = 5;
    rv.snapshot.bgp_valid = true; rv.snapshot.bgp_established = 9; rv.snapshot.bgp_total = 11;
    rv.snapshot.wg_valid = true; rv.snapshot.wg_active = 4; rv.snapshot.wg_total = 6;
    rv.snapshot.vrrp_valid = true; rv.snapshot.vrrp_master = 5; rv.snapshot.vrrp_total = 5;
    rv.link.configured = true;
    rv.link.connected = true;
    router_history_push(&rv.history, 150000000, 42000000);
    router_history_push(&rv.history, 90000000, 20000000);
    render_router_face(&g, &rv, &router_clock);
    uint8_t live[DISP_W * BUF_H / 8];
    memcpy(live, u8g2_GetBufferPtr(&g), sizeof live);
    assert(memcmp(no_data, live, sizeof live));
    rv.snapshot.wan_rx_bps = 250000000;
    render_router_face(&g, &rv, &router_clock);
    assert(memcmp(live, u8g2_GetBufferPtr(&g), sizeof live));
    memcpy(live, u8g2_GetBufferPtr(&g), sizeof live);
    rv.link.connected = false;
    rv.link.age_s = 12;
    render_router_face(&g, &rv, &router_clock);
    assert(memcmp(live, u8g2_GetBufferPtr(&g), sizeof live));
    router_clock.time_valid = false;
    render_router_face(&g, &rv, &router_clock);
    assert(memcmp(live, u8g2_GetBufferPtr(&g), sizeof live));
    puts("router face renders data and link state");
}
