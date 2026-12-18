---
title: Time Reference Service
sidebar_label: Time Reference Service
sidebar_position: 13
---

# Time Reference Service

## Overview {#overview}

The time reference service gives a device an **accurate UTC reference point plus the rules for the timezone the device is in**, so it can discipline its own clock and display local time correctly. It rides the dynamic-configuration API (`tuya.device.dynamic.config.get` 2.0), `timezone` type. The timezone comes from the **device's registration at activation**; the application cannot switch it at runtime.

What the device gets:

| Category | Content |
| --- | --- |
| Time reference | The UTC instant sampled when the cloud answered |
| Timezone rule | The base offset, for example `-05:00` |
| Daylight-saving rule | The nearest daylight-saving start and end windows |
| Acknowledge id | `ack_id`, which tells the cloud "I have stored this rule" |

### Where it fits {#scenarios}

- **Devices with a display**: a board with no network time source uses this to get an accurate UTC starting point.
- **Regions with daylight saving**: the DST windows come back directly, and the application uses them to derive local time.
- **Scheduled tasks**: alarms, timers and scheduled recording need correct local time to avoid being an hour off on a switch day.
- **Logs and telemetry**: makes device-reported timestamps trustworthy for time-series analysis in the cloud.

### What it is not {#not-a-clock}

- **It is not a "what time is it" query.** The cloud reports the instant of its answer; the device combines that with its own monotonic counter to derive the current time. Do not poll it as a live clock.
- **It does not set the device clock.** The module writes no RTC and no system time; whether and when to correct the clock is the application's decision.
- **It persists nothing.** The SDK's platform layer has no storage interface; where and when to store the rule is the application's business.

Some products call this capability "the clock service"; it is the same thing.

## Before You Start {#prerequisites}

1. The device is activated and holds a usable `iot_client_t`.

```c
#include "tuya_dynamic_config.h"
```

## API {#api}

```c
int tuya_dynamic_config_time_get(iot_client_t *client,
                                 tuya_dynamic_config_time_t *out,
                                 iot_atop_rejection_t *rejection);

int tuya_dynamic_config_time_ack(iot_client_t *client,
                                 const tuya_dynamic_config_time_t *ref,
                                 iot_atop_rejection_t *rejection);
```

| Parameter | Meaning |
| --- | --- |
| `client` | Activated device client; handles authentication and transport |
| `out` / `ref` | The query fills `out`, zeroed before the call; pass the query result back unchanged as `ref` when acknowledging |
| `rejection` | Optional. Carries the cloud's error code and message |

`OPRT_OK` means success; anything else is an error code, see [Errors](#errors).

### Acknowledge after persisting, never before {#ack}

A response that carries a rule also carries an `ack_id`. **Until the device acknowledges it, the cloud treats the rule as unsynchronized for a short window (ten minutes) and re-sends it on every query.** After the ack, the cloud stops re-sending an unchanged rule for up to a month.

The only purpose of this mechanism is to **reduce writes to the device's flash**, so the order cannot be reversed:

1. Query, and receive the rule plus its `ack_id`.
2. Write the rule to persistent storage.
3. Call `tuya_dynamic_config_time_ack()`.

Acking first, or acking without storing, tells the cloud "I already have it" when the device does not—and the rule may then be unavailable the next time it is actually needed.

A failed ack is **not fatal**: the cloud keeps offering the rule while the window is open, so the application can retry later or simply wait for the next boot. An empty `ack_id` means there was nothing new to acknowledge; calling the ack function then returns `OPRT_INVALID_PARAMETER`, and it should not be retried.

### Key points {#key-points}

**The timezone rule may be absent, and that is normal.** The cloud sends it **incrementally**: when the rule has not changed it omits `stdTimeZone` / `dstIntervals` and the `ack_id` with them. So `timezone_present` can be `false`.

| Case | Meaning | What to do |
| --- | --- | --- |
| `timezone_present == true` | This response carries the full rule | Store it, then acknowledge |
| `timezone_present == false` | The rule is unchanged | **Keep the rule you stored last time**; nothing to acknowledge |

This is the easiest part of the interface to get wrong. `false` **does not** mean "this device has no timezone", and it is **not** a failure. Treating it as "reset to UTC" loses the user's timezone on every boot after the first—and the cloud response looks entirely successful, so there is no error to investigate.

If the device has never received a rule (first boot, and this response did not carry one), it can only fall back to UTC, and should say so explicitly.

**Pair the reference point with a monotonic counter.** `server_utc` is a sample, not live. Store it together with the monotonic millisecond reading taken when you received it, then derive the current time from the difference. Do not derive it from the device's own clock; that leads straight back to the inaccurate clock.

**The base offset excludes daylight saving.** `std_offset_seconds` is the base offset; while the current instant falls inside a DST window, add one hour.

**DST windows are half-open.** `[start, end)`, nearest window in time first.

### Types {#types}

```c
typedef struct {
    int64_t start;  /* UTC epoch seconds; the interval starts here */
    int64_t end;    /* UTC epoch seconds; the interval ends just before here */
} tuya_dynamic_config_dst_interval_t;

typedef struct {
    int32_t std_offset_seconds;   /* base offset, DST excluded */
    uint8_t dst_count;            /* DST windows; 0 means the region has no DST */
    tuya_dynamic_config_dst_interval_t dst[TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS];
} tuya_dynamic_config_timezone_t;

typedef struct {
    int64_t server_utc;           /* UTC seconds sampled when the cloud answered */
    char    ack_id[32];           /* acknowledge id; empty means nothing new */
    bool    timezone_present;     /* whether this response carried a rule */
    tuya_dynamic_config_timezone_t timezone;  /* valid only when timezone_present is true */
} tuya_dynamic_config_time_t;
```

Computing the effective offset:

```c
int32_t effective_offset(const tuya_dynamic_config_timezone_t *tz, int64_t utc_now)
{
    for (uint8_t i = 0; i < tz->dst_count; i++) {
        if (utc_now >= tz->dst[i].start && utc_now < tz->dst[i].end) {
            return tz->std_offset_seconds + 3600;
        }
    }
    return tz->std_offset_seconds;
}
```

### Errors {#errors}

Query function:

| Return code | Meaning | Suggested handling |
| --- | --- | --- |
| `OPRT_OK` | Success | — |
| `OPRT_INVALID_PARAMETER` | Bad arguments | Check pointers |
| `OPRT_UNINITIALIZED` | Client not initialized or not activated | Activate the device first |
| `OPRT_INVALID_RESULT` | The response lacks the reference point | Retry later |
| `OPRT_ATOP_BUSINESS_ERROR` | The cloud rejected the call | Read `rejection` |
| Anything else | Network or transport failure | Retry later |

Ack function: bad arguments or an empty `ack_id` return `OPRT_INVALID_PARAMETER`; the rest are as above. **A failed ack need not interrupt the flow**—the rule is already in hand and the cloud will offer it again while the window is open.

Note that **a missing timezone rule is not an error; a missing reference point is**. The former is the normal shape, the latter means the whole call has no usable result.

### Where to call from {#blocking}

Both functions **block until the network answers**. Call them from your own worker thread or the application loop. Do **not** call them from a message callback or an audio callback.

## Example {#example}

```c
#include "tuya_dynamic_config.h"

typedef struct {
    int64_t         server_utc;    /* the instant the cloud reported */
    int64_t         sampled_ms;    /* monotonic ms when it arrived */
    bool            has_rule;
    tuya_dynamic_config_timezone_t rule;
} clock_state_t;

static clock_state_t s_clock;

void sync_time(iot_client_t *iot)
{
    tuya_dynamic_config_time_t ref = {0};
    iot_atop_rejection_t rej = {0};

    int rc = tuya_dynamic_config_time_get(iot, &ref, &rej);
    if (rc != OPRT_OK) {
        log_warn("time sync failed: rc=%d code=%s msg=%s", rc, rej.code, rej.msg);
        return;
    }

    /* Store the reference with the monotonic reading */
    s_clock.server_utc = ref.server_utc;
    s_clock.sampled_ms = (int64_t)iot->pal->time_ms();

    /* Overwrite only when this response carried a rule */
    if (ref.timezone_present) {
        s_clock.rule     = ref.timezone;
        s_clock.has_rule = true;
        storage_write("tz", &s_clock.rule, sizeof(s_clock.rule));

        /* Acknowledge only after storing; failure does not abort */
        if (ref.ack_id[0]) {
            iot_atop_rejection_t arej = {0};
            if (tuya_dynamic_config_time_ack(iot, &ref, &arej) != OPRT_OK) {
                log_warn("tz ack failed; the cloud will resend");
            }
        }
    }

    log_info("synced, has_rule=%d dst_windows=%d",
             s_clock.has_rule, s_clock.rule.dst_count);
}

/* Derive the current UTC at any later instant */
int64_t utc_now(iot_client_t *iot)
{
    int64_t elapsed = (int64_t)iot->pal->time_ms() - s_clock.sampled_ms;
    return s_clock.server_utc + (elapsed >= 0 ? elapsed / 1000 : 0);
}
```

A complete runnable program is in `examples/posix/biz-services/time_demo.c`, including acknowledging, converting to local time, computing the device clock skew, and a second call that arrives without a rule.

## Build configuration {#build-config}

The DST window capacity defaults to 4 and is adjustable at build time:

```cmake
target_compile_definitions(your_app PRIVATE TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS=6)
```

When the cloud sends more windows than the capacity, only the first N (nearest in time) are kept and a warning is logged; a rule is never silently truncated in half. The definition must apply to the target that **compiles `biz-client`**.

## When to call {#when}

There is no mandated interval. Typical moments:

- Once after boot, when networking is up.
- Once after a long sleep (on some platforms the monotonic clock stops across deep sleep).
- Once a day, covering DST switches.

Do not put it in the main loop; every call is a complete network round trip. The ack mechanism already guarantees a rule is not lost, so there is no need to re-query just to "confirm the sync worked".

## See also {#see-also}

- Interface definition and every field: `modules/biz-client/include/tuya_dynamic_config.h`
- Runnable example: `examples/posix/biz-services/time_demo.c`
- Example walkthrough: `examples/posix/biz-services/README.md`
- Weather service: [Weather Service](weather-service.md)
- Domain vocabulary: Time reference and Timezone rule in `modules/biz-client/CONTEXT.md`
