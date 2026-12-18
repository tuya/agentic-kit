/**
 * @file time_demo.c
 * @brief Fetch the server time reference and apply it to an in-memory clock.
 *
 * This is a time-synchronisation service, not a live clock query: the cloud
 * returns a UTC reference sampled when it answered, plus the timezone/DST rule.
 * The demo shows what an application does with that reference:
 *
 *   1. keep the rule it already holds (the cloud sends `config` incrementally,
 *      so a response may carry none | that is "unchanged", not "no timezone");
 *   2. acknowledge the rule once it is stored, so the cloud stops re-sending it
 *      (this is what protects the device's flash from repeated writes);
 *   3. derive the current UTC instant from the reference plus monotonic elapsed
 *      time, never by calling the reference a clock;
 *   4. decide whether that instant is in daylight saving, using the windows;
 *   5. compute local time;
 *   6. compare with the device clock and report the offset it would correct.
 *
 * The clock state is in memory only: no file, no NVS, no system call. Writing
 * the device clock is the application's job, so the code stays where `--set-clock`
 * would call settimeofday() and says what it would do rather than doing it.
 */

#include "demo_support.h"
#include "tuya_dynamic_config.h"

#include <stdio.h>
#include <string.h>

/* What an application persists: the last rule it accepted, and the reference
 * it was disciplined to. Kept in static storage because it outlives a call. */
typedef struct {
    bool                  have_rule;   /* a rule has ever been accepted        */
    tuya_dynamic_config_timezone_t rule; /* last accepted timezone/DST rule    */
    int64_t               ref_utc;     /* server UTC at ref_ms                 */
    int64_t               ref_ms;      /* monotonic ms when ref_utc was sampled */
    bool                  have_ref;
} clock_state_t;

static clock_state_t s_clock;

/* "YYYY-MM-DD HH:MM:SS" in UTC for an epoch that may be outside time_t. */
static void print_instant(const char *label, int64_t utc)
{
    char buf[32];
    demo_format_utc(buf, sizeof(buf), utc);
    printf("  %-22s %s UTC  (%lld)\n", label, buf, (long long)utc);
}

/* UTC now, from the reference plus elapsed monotonic time. This is the whole
 * point of a reference instead of a clock read. */
static int64_t clock_utc_now(const iot_client_t *client)
{
    if (!s_clock.have_ref) return 0;
    int64_t elapsed = demo_now_ms(client) - s_clock.ref_ms;
    return s_clock.ref_utc + (elapsed >= 0 ? elapsed / 1000 : 0);
}

/* Whether a UTC instant falls inside one of the stored DST windows. The header
 * defines the window as [start, end). */
static bool clock_in_dst(int64_t utc, int *window_index)
{
    for (unsigned i = 0; i < s_clock.rule.dst_count; ++i) {
        if (utc >= s_clock.rule.dst[i].start && utc < s_clock.rule.dst[i].end) {
            if (window_index) *window_index = (int)i;
            return true;
        }
    }
    return false;
}

static void print_rule(const tuya_dynamic_config_timezone_t *rule)
{
    char offset[8];
    demo_format_offset(offset, sizeof(offset), rule->std_offset_seconds);
    printf("  std offset            %s (%d s)\n", offset, (int)rule->std_offset_seconds);
    printf("  DST windows           %u\n", (unsigned)rule->dst_count);
    for (unsigned i = 0; i < rule->dst_count; ++i) {
        char start[32], end[32];
        demo_format_utc(start, sizeof(start), rule->dst[i].start);
        demo_format_utc(end, sizeof(end), rule->dst[i].end);
        printf("    [%u] %s -> %s UTC\n", i, start, end);
    }
}

/* Step 1: adopt the reference, and adopt or keep the rule. */
static void apply_reference(const iot_client_t *client,
                            const tuya_dynamic_config_time_t *ref)
{
    printf("\n-- applying the reference --\n");

    if (ref->timezone_present) {
        /* A new or changed rule. An application persists this here; the demo
         * keeps it in memory and says what it would write. */
        s_clock.rule = ref->timezone;
        s_clock.have_rule = true;
        printf("  rule                  accepted from this response\n");
        printf("  -> would persist: %u DST window(s), base offset %d s\n",
               (unsigned)s_clock.rule.dst_count,
               (int)s_clock.rule.std_offset_seconds);
    } else if (s_clock.have_rule) {
        /* The incremental case. This is the branch that is easy to get wrong:
         * timezone_present == false on a successful call does NOT mean the
         * device has no timezone. */
        printf("  rule                  not sent; keeping the stored one\n");
    } else {
        /* Nothing stored and nothing sent: the device is not yet timezone-
         * aware. A real product decides its fallback here (UTC is the only
         * safe assumption). */
        printf("  rule                  none this response and none stored; "
               "keeping UTC\n");
    }

    s_clock.ref_utc = ref->server_utc;
    s_clock.ref_ms = demo_now_ms(client);
    s_clock.have_ref = true;
    printf("  reference             anchored to the monotonic clock\n");
}

/* Step 2: acknowledge the rule now that it is stored. This runs after
 * apply_reference() on purpose: the demo's "storage" is the in-memory rule
 * above, and a real product acks only after writing flash. A failed ack is not
 * fatal — the cloud offers the rule again on the next get. */
static void acknowledge(const iot_client_t *client,
                        const tuya_dynamic_config_time_t *ref)
{
    printf("\n-- acknowledging --\n");
    if (!ref->timezone_present || ref->ack_id[0] == '\0') {
        printf("  ack                   nothing new to acknowledge\n");
        return;
    }
    printf("  rule                  stored (in memory for this demo)\n");
    iot_atop_rejection_t rej;
    memset(&rej, 0, sizeof(rej));
    int rc = tuya_dynamic_config_time_ack((iot_client_t *)client, ref, &rej);
    if (rc == OPRT_OK) {
        printf("  ack                   sent for id %s; the cloud may now stop "
               "re-sending this rule\n", ref->ack_id);
    } else {
        printf("  ack                   failed; the cloud will offer the rule "
               "again\n");
        demo_print_rejection(rc, &rej);
    }
}

static void report_now(const iot_client_t *client, const char *label)
{
    printf("\n-- %s --\n", label);

    if (!s_clock.have_ref) {
        printf("  no reference yet; cannot derive the current instant.\n");
        return;
    }

    int64_t utc = clock_utc_now(client);
    print_instant("derived UTC now", utc);
    printf("  ref anchored          %lld ms ago\n",
           (long long)(demo_now_ms(client) - s_clock.ref_ms));

    if (!s_clock.have_rule) {
        printf("  local now             same as UTC (no rule)\n");
        return;
    }

    int window = -1;
    bool in_dst = clock_in_dst(utc, &window);
    char std_offset[8], eff_offset[8];
    demo_format_offset(std_offset, sizeof(std_offset),
                       s_clock.rule.std_offset_seconds);
    int32_t effective = s_clock.rule.std_offset_seconds + (in_dst ? 3600 : 0);
    demo_format_offset(eff_offset, sizeof(eff_offset), effective);

    printf("  standard offset       %s\n", std_offset);
    if (s_clock.rule.dst_count == 0) {
        printf("  daylight saving       not used at this location\n");
    } else if (in_dst) {
        printf("  daylight saving       in effect (window [%d])\n", window);
    } else {
        printf("  daylight saving       not in effect\n");
    }
    printf("  effective offset      %s\n", eff_offset);

    char local[32];
    demo_format_utc(local, sizeof(local), utc + effective);
    printf("  local now             %s\n", local);

    /* Step 5: what the app would correct. The device clock is the PAL UTC
     * source; a negative delta means the device is ahead. */
    int64_t device_utc = (int64_t)(client->pal->wal_clock_time() / 1000U);
    print_instant("device clock", device_utc);
    printf("  would correct by      %+lld s\n", (long long)(utc - device_utc));
    printf("  (the SDK never writes the clock; see --set-clock)\n");
}

static void usage(const char *argv0)
{
    printf("Usage: %s [--set-clock]\n\n"
           "Fetches the server time reference, then shows the derived UTC instant,\n"
           "the resolved timezone and whether daylight saving is in effect.\n\n"
           "  --set-clock  Also report the settimeofday() call an application would\n"
           "               make. Not executed: this demo never changes the host clock.\n\n"
           "Credentials come from TUYA_DEVICE_ID, TUYA_SECRET_KEY and TUYA_CA_FILE;\n"
           "TUYA_REGION is optional and defaults to AY. No local_key is needed.\n\n"
           "Note: the request is signed with the platform UTC clock, so a device\n"
           "must already have some UTC source (RTC, SNTP or a build-time fallback)\n"
           "before the first sync; this service cannot be the first source of time.\n",
           argv0);
}

int main(int argc, char **argv)
{
    bool set_clock = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(argv[0]);
            return 0;
        }
        if (!strcmp(argv[i], "--set-clock")) {
            set_clock = true;
        } else {
            fprintf(stderr, "Unknown argument: %s (try --help)\n", argv[i]);
            return 1;
        }
    }

    iot_client_t *client = NULL;
    int rc = demo_client_open(&client);
    if (rc != OPRT_OK) return 1;

    printf("=== time reference demo ===\n");
    printf("devid          ");
    demo_print_masked_devid(client->devid);
    printf("\n");

    /* Two calls on purpose. The second one demonstrates the incremental
     * contract: if the rule is unchanged the cloud omits it, and the demo shows
     * that the stored rule survives. */
    static tuya_dynamic_config_time_t ref;
    iot_atop_rejection_t rej;

    for (int pass = 1; pass <= 2; ++pass) {
        memset(&ref, 0, sizeof(ref));
        memset(&rej, 0, sizeof(rej));
        int64_t t0 = demo_now_ms(client);
        rc = tuya_dynamic_config_time_get(client, &ref, &rej);
        long ms = (long)(demo_now_ms(client) - t0);
        printf("\n-- sync pass %d: tuya.device.dynamic.config.get v2.0 "
               "| %ld ms --\n", pass, ms);
        if (rc != OPRT_OK) {
            demo_print_rejection(rc, &rej);
            demo_client_close(client);
            return 1;
        }
        print_instant("server reference", ref.server_utc);
        printf("  timezone in this resp %s\n", ref.timezone_present ? "yes" : "no");
        if (ref.timezone_present) print_rule(&ref.timezone);
        apply_reference(client, &ref);
        acknowledge(client, &ref);
        report_now(client, pass == 1 ? "after the first sync"
                                     : "after the second sync");
    }

    if (!s_clock.have_rule) {
        printf("\nNo timezone rule was returned by either pass. The device keeps\n"
               "UTC; a product would retry later or ship a fallback rule.\n");
    }

    if (set_clock) {
        int64_t utc = clock_utc_now(client);
        int64_t now_ms = demo_now_ms(client) - s_clock.ref_ms;
        printf("\n-- --set-clock --\n");
        printf("An application would now call settimeofday() with { tv_sec = %lld,"
               " tv_usec = %03d }.\n", (long long)utc,
               (int)((now_ms % 1000) * 1000));
        printf("Not executed: this demo never changes the host clock, and the SDK\n"
               "never does either. On Linux this needs root or CAP_SYS_TIME; on a\n"
               "board without an RTC, apply it and then expect wall time to drift\n"
               "from the reference between syncs.\n");
    }

    demo_client_close(client);
    return 0;
}
