#include "router_model.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char sample[] =
    "{\"v\":1,\"host\":\"router\",\"time_ms\":200000,\"collector\":null,\"sections\":{"
    "\"wan\":{\"source\":\"dashboard\",\"schema\":1,\"time_ms\":1234,\"interval_ms\":1000,"
      "\"data\":{\"interfaces\":[\"ppp0\"],\"missing\":[],\"no_rate\":[],"
      "\"rx_bps\":150000000,\"tx_bps\":42000000,\"rx_pps\":1234.5,\"tx_pps\":321,"
      "\"rx_bytes\":1099511627776,\"tx_bytes\":1073741824}},"
    "\"system\":{\"source\":\"dashboard\",\"schema\":1,\"time_ms\":1234,\"interval_ms\":1000,"
      "\"data\":{\"cpu_percent\":23.4,\"cpus_percent\":[1],\"load\":[0.42,0.37,0.31],"
      "\"memory\":{\"total_kib\":16777216,\"available_kib\":13631488,"
                 "\"swap_total_kib\":4194304,\"swap_free_kib\":2097152},"
      "\"uptime_s\":90061,\"conntrack_count\":2412,\"conntrack_max\":262144,"
      "\"root_fs_total_bytes\":1099511627776,\"root_fs_available_bytes\":824633720832,"
      "\"temperatures\":[{\"name\":\"a\",\"celsius\":47.0},{\"name\":\"b\",\"celsius\":52.5}],"
      "\"interrupts_per_s\":1,\"softirqs_per_s\":2,\"context_switches_per_s\":3}},"
    "\"interfaces\":{\"source\":\"dashboard\",\"schema\":1,\"time_ms\":1234,\"interval_ms\":1000,"
      "\"data\":[{\"up\":true,\"oper\":\"up\",\"lower_up\":true,\"rx_errors\":1,\"tx_errors\":2,"
                   "\"rx_dropped\":3,\"tx_dropped\":0},"
                 "{\"up\":true,\"oper\":\"unknown\",\"lower_up\":true},"
                 "{\"up\":false,\"oper\":\"down\",\"lower_up\":false}]},"
    "\"frr\":{\"source\":\"collector\",\"schema\":1,\"time_ms\":1234,\"interval_ms\":null,"
      "\"data\":{\"bgp\":[{\"state\":\"Established\"},{\"state\":\"Active\"},{\"state\":\"Established\"}],"
                 "\"ospf\":[],\"ospf6\":[],\"bfd\":[],\"errors\":[]}},"
    "\"wireguard\":{\"source\":\"collector\",\"schema\":1,\"time_ms\":1234,\"interval_ms\":null,"
      "\"data\":{\"devices\":[{\"peers\":[{\"latest_handshake_s\":150},"
                 "{\"latest_handshake_s\":10},{\"latest_handshake_s\":null}]}],\"error\":null}},"
    "\"vrrp\":{\"source\":\"dashboard\",\"schema\":1,\"time_ms\":1234,\"interval_ms\":1000,"
      "\"data\":[{\"master\":true,\"up\":true},{\"master\":false,\"up\":true}]},"
    "\"future\":{\"source\":\"dashboard\",\"schema\":2,\"time_ms\":1234,\"interval_ms\":1000,"
      "\"data\":{\"anything\":true}}}}";

int main(void)
{
    router_snapshot_t s;
    assert(router_snapshot_parse(sample, sizeof sample - 1, &s));
    assert(s.valid);
    assert(!strcmp(s.host, "router") && s.time_ms == 200000);
    assert(s.has_wan && s.wan_rated && !s.wan_incomplete);
    assert(s.wan_rx_bps == 150000000 && s.wan_tx_bps == 42000000);
    assert(s.wan_rx_pps == 1234.5 && s.wan_tx_pps == 321);
    assert(s.wan_rx_bytes == 1099511627776.0 && s.wan_tx_bytes == 1073741824.0);
    assert(s.has_system && s.cpu_valid && s.cpu_percent == 23.4);
    assert(s.load_valid && s.load[0] == 0.42 && s.load[2] == 0.31);
    assert(s.mem_valid && s.mem_total_kib == 16777216 && s.mem_avail_kib == 13631488);
    assert(s.swap_valid && s.swap_total_kib == 4194304 && s.swap_free_kib == 2097152);
    assert(s.rootfs_valid && s.rootfs_total_bytes == 1099511627776.0 &&
           s.rootfs_available_bytes == 824633720832.0);
    assert(s.uptime_valid && s.uptime_s == 90061);
    assert(s.temp_valid && s.temp_max_c == 52.5);
    assert(s.conntrack_valid && s.conntrack_count == 2412 && s.conntrack_max == 262144);
    assert(s.has_interfaces && s.if_total == 3 && s.if_up == 2);
    assert(s.bgp_valid && s.bgp_established == 2 && s.bgp_total == 3);
    assert(s.wg_valid && s.wg_active == 1 && s.wg_total == 3);
    assert(s.vrrp_valid && s.vrrp_master == 1 && s.vrrp_total == 2);

    /* interval_ms null: WAN totals exist but rates wait for the next sample. */
    const char first_sample[] =
        "{\"v\":1,\"host\":null,\"time_ms\":0,\"collector\":null,\"sections\":{"
        "\"wan\":{\"schema\":1,\"interval_ms\":null,\"source\":\"dashboard\",\"time_ms\":0,"
        "\"data\":{\"interfaces\":[\"ppp0\"],\"missing\":[],\"no_rate\":[],"
        "\"rx_bps\":0,\"tx_bps\":0,\"rx_pps\":0,\"tx_pps\":0,\"rx_bytes\":10,\"tx_bytes\":20}}}}";
    assert(router_snapshot_parse(first_sample, sizeof first_sample - 1, &s));
    assert(s.host[0] == 0 && s.has_wan && !s.wan_rated && s.wan_rx_bytes == 10);

    /* A newer section schema is ignored without failing the snapshot. */
    const char newer_schema[] =
        "{\"v\":1,\"host\":\"r\",\"time_ms\":5,\"collector\":null,\"sections\":{"
        "\"system\":{\"schema\":2,\"interval_ms\":1000,\"source\":\"dashboard\",\"time_ms\":5,"
        "\"data\":{\"cpu_percent\":99}}}}";
    assert(router_snapshot_parse(newer_schema, sizeof newer_schema - 1, &s));
    assert(!s.has_system);

    /* Nullable system values leave valid flags false. */
    const char nulls[] =
        "{\"v\":1,\"host\":\"r\",\"time_ms\":5,\"collector\":null,\"sections\":{"
        "\"system\":{\"schema\":1,\"interval_ms\":null,\"source\":\"dashboard\",\"time_ms\":5,"
        "\"data\":{\"cpu_percent\":null,\"load\":null,\"memory\":{\"total_kib\":null,\"available_kib\":null},"
        "\"temperatures\":[],\"uptime_s\":null,\"conntrack_count\":null}}}}";
    assert(router_snapshot_parse(nulls, sizeof nulls - 1, &s));
    assert(s.has_system && !s.cpu_valid && !s.load_valid && !s.mem_valid && !s.swap_valid &&
           !s.rootfs_valid && !s.temp_valid && !s.uptime_valid && !s.conntrack_valid);

    /* Malformed envelopes fail; bad sections are ignored. */
    const char bad_v[] = "{\"v\":2,\"sections\":{}}";
    assert(!router_snapshot_parse(bad_v, sizeof bad_v - 1, &s));
    assert(!router_snapshot_parse("{}", 2, &s));
    assert(!router_snapshot_parse("[]", 2, &s));
    assert(!router_snapshot_parse("{", 1, &s));
    const char bad_wan[] =
        "{\"v\":1,\"sections\":{\"wan\":{\"schema\":1,\"interval_ms\":1000,\"source\":\"dashboard\","
        "\"time_ms\":0,\"data\":[1,2,3]}}}";
    assert(router_snapshot_parse(bad_wan, sizeof bad_wan - 1, &s));
    assert(!s.has_wan);

    /* WAN history keeps the newest 300 samples in chronological order. */
    router_history_t h;
    router_history_clear(&h);
    for (int i = 0; i < 305; ++i)
        router_history_push(&h, i * 1000.0, i * 10.0);
    assert(h.count == ROUTER_HISTORY_MAX);
    double rx, tx;
    router_history_get(&h, 0, &rx, &tx);
    assert(rx == 5000.0 && tx == 50.0);
    router_history_get(&h, 299, &rx, &tx);
    assert(rx == 304000.0 && tx == 3040.0);

    assert(router_url_valid("http://192.0.2.1:8180"));
    assert(router_url_valid("http://192.0.2.1:8180/"));
    assert(router_url_valid("http://router.invalid"));
    assert(!router_url_valid("https://192.0.2.1:8180"));
    assert(!router_url_valid("http://"));
    assert(!router_url_valid("http://192.0.2.1:8180/events"));
    assert(!router_url_valid("http://192.0.2.1:0"));
    assert(!router_url_valid("http://192.0.2.1:70000"));
    assert(!router_url_valid("http://192.0.2.1:"));
    assert(!router_url_valid("http://192.0.2.1:abc"));
    assert(!router_url_valid("http://host."));

    puts("RouterDebian snapshot parse, ignores and WAN history OK");
    return 0;
}
