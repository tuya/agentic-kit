/**
 * @file weather_demo.c
 * @brief Print current conditions and a daily forecast, timing each round trip.
 *
 * The two modes are separate cloud interfaces behind separate entry points:
 * current answers the unsuffixed w.* codes, forecast answers the w.date.N
 * series. Each call below is one signed HTTPS round trip, so the elapsed time
 * printed next to it is the number a product actually pays.
 *
 * The `present` bitmap is the point of the field dump: uvi, co and the
 * temperatures are legitimately 0, so a zero value alone cannot tell "the cloud
 * did not return this" from "the cloud returned 0". Every line therefore shows
 * either the value or an explicit "not returned".
 */

#include "demo_support.h"
#include "tuya_weather.h"

#include <stdio.h>
#include <string.h>

/* Prints "value" or "not returned" for a bitmap-gated integer. */
static void put_int(const char *name, uint32_t present, uint32_t bit,
                    int32_t value, const char *unit, const char *indent)
{
    if (present & bit) {
        printf("%s%-16s %d%s\n", indent, name, (int)value, unit);
    } else {
        printf("%s%-16s not returned\n", indent, name);
    }
}

static void put_text(const char *name, uint32_t present, uint32_t bit,
                     const char *value, const char *indent)
{
    if (present & bit) {
        printf("%s%-16s %s\n", indent, name, value);
    } else {
        printf("%s%-16s not returned\n", indent, name);
    }
}

static void print_condition(const char *name, uint32_t present, uint32_t bit,
                            int32_t code, const char *indent)
{
    if (!(present & bit)) {
        printf("%s%-16s not returned\n", indent, name);
        return;
    }
    const char *label = demo_condition_name(code);
    if (label) {
        printf("%s%-16s %s (%d)\n", indent, name, label, (int)code);
    } else {
        printf("%s%-16s unassigned code %d\n", indent, name, (int)code);
    }
}

static void print_location(const tuya_weather_location_t *loc)
{
    /* The location struct has no bitmap: all three fields are strings, so an
     * absent one is the empty string. */
    printf("  location      %s%s%s%s%s\n",
           loc->city[0] ? loc->city : "(city not returned)",
           loc->area[0] ? ", " : "",
           loc->area[0] ? loc->area : "",
           loc->ad_region_code[0] ? "  " : "",
           loc->ad_region_code[0] ? loc->ad_region_code : "");
}

static void print_current(const tuya_weather_current_t *c,
                          const tuya_weather_location_t *loc, long ms)
{
    printf("\n-- current conditions (w.* unsuffixed) | %ld ms --\n", ms);
    print_location(loc);

    put_int("temperature", c->present, TUYA_WEATHER_CURRENT_TEMPERATURE,
            c->temperature, " °C", "  ");
    put_int("real feel", c->present, TUYA_WEATHER_CURRENT_REAL_FEEL,
            c->real_feel, " °C", "  ");
    put_int("humidity", c->present, TUYA_WEATHER_CURRENT_HUMIDITY,
            c->humidity, " %", "  ");
    print_condition("condition", c->present, TUYA_WEATHER_CURRENT_CONDITION,
                    c->condition, "  ");
    put_int("pressure", c->present, TUYA_WEATHER_CURRENT_PRESSURE,
            c->pressure, " mbar", "  ");
    put_int("uv index", c->present, TUYA_WEATHER_CURRENT_UVI,
            c->uvi, "", "  ");
    put_int("wind level", c->present, TUYA_WEATHER_CURRENT_WIND_LEVEL,
            c->wind_level, "", "  ");
    put_text("wind speed", c->present, TUYA_WEATHER_CURRENT_WIND_SPEED,
             c->wind_speed, "  ");
    put_text("wind dir", c->present, TUYA_WEATHER_CURRENT_WIND_DIR,
             c->wind_dir, "  ");
    /* The header notes LOCAL is honoured in forecast mode only: current mode
     * answers GMT regardless, which is why this call asks for GMT. */
    put_text("sunrise (GMT)", c->present, TUYA_WEATHER_CURRENT_SUNRISE,
             c->sunrise, "  ");
    put_text("sunset (GMT)", c->present, TUYA_WEATHER_CURRENT_SUNSET,
             c->sunset, "  ");

    printf("  -- air quality --\n");
    put_int("aqi", c->present, TUYA_WEATHER_CURRENT_AQI, c->aqi, "", "  ");
    put_int("quality level", c->present, TUYA_WEATHER_CURRENT_QUALITY_LEVEL,
            c->quality_level, "", "  ");
    put_int("pm25", c->present, TUYA_WEATHER_CURRENT_PM25, c->pm25, " µg/m³", "  ");
    put_int("pm10", c->present, TUYA_WEATHER_CURRENT_PM10, c->pm10, " µg/m³", "  ");
    put_int("o3", c->present, TUYA_WEATHER_CURRENT_O3, c->o3, " µg/m³", "  ");
    put_int("no2", c->present, TUYA_WEATHER_CURRENT_NO2, c->no2, " µg/m³", "  ");
    put_int("co", c->present, TUYA_WEATHER_CURRENT_CO, c->co, " µg/m³", "  ");
    put_int("so2", c->present, TUYA_WEATHER_CURRENT_SO2, c->so2, " µg/m³", "  ");

    printf("  cache hint      %u min\n", (unsigned)c->expiration_minutes);
}

static void print_day(unsigned index, const tuya_weather_day_t *d)
{
    /* w.date.N is a control code and is not echoed back: sunrise (local) is the
     * only per-day date anchor, so it doubles as the day label. */
    if (d->present == 0) {
        printf("  day %u          no data\n", index);
        return;
    }
    printf("  day %u          %s\n", index,
           (d->present & TUYA_WEATHER_DAY_SUNRISE) ? d->sunrise : "(date not returned)");
    put_int("  high", d->present, TUYA_WEATHER_DAY_HIGH, d->high, " °C", "    ");
    put_int("  low", d->present, TUYA_WEATHER_DAY_LOW, d->low, " °C", "    ");
    put_int("  temperature", d->present, TUYA_WEATHER_DAY_TEMPERATURE,
            d->temperature, " °C", "    ");
    print_condition("  condition", d->present, TUYA_WEATHER_DAY_CONDITION,
                    d->condition, "    ");
    put_int("  humidity", d->present, TUYA_WEATHER_DAY_HUMIDITY, d->humidity, " %", "    ");
    put_int("  pressure", d->present, TUYA_WEATHER_DAY_PRESSURE, d->pressure, " mbar", "    ");
    put_int("  uv index", d->present, TUYA_WEATHER_DAY_UVI, d->uvi, "", "    ");
    put_text("  wind speed", d->present, TUYA_WEATHER_DAY_WIND_SPEED, d->wind_speed, "    ");
    put_text("  wind dir", d->present, TUYA_WEATHER_DAY_WIND_DIR, d->wind_dir, "    ");
    put_text("  sunrise", d->present, TUYA_WEATHER_DAY_SUNRISE, d->sunrise, "    ");
    put_text("  sunset", d->present, TUYA_WEATHER_DAY_SUNSET, d->sunset, "    ");
}

static void print_forecast(const tuya_weather_forecast_t *f,
                           const tuya_weather_location_t *loc, long ms)
{
    printf("\n-- daily forecast (w.date.%u) | %ld ms --\n",
           (unsigned)f->day_count, ms);
    print_location(loc);
    for (unsigned i = 0; i < f->day_count; ++i) print_day(i, &f->days[i]);
    printf("  cache hint      %u min\n", (unsigned)f->expiration_minutes);
}

static void usage(const char *argv0)
{
    printf("Usage: %s [DAYS]\n"
           "  DAYS  1..%d forecast days, default 3\n\n"
           "Runs both weather modes: current conditions, then the forecast.\n"
           "Credentials come from TUYA_DEVICE_ID, TUYA_SECRET_KEY and TUYA_CA_FILE;\n"
           "TUYA_REGION is optional and defaults to AY. No local_key is needed:\n"
           "ATOP signs and encrypts with devid + secret_key.\n",
           argv0, TUYA_WEATHER_MAX_FORECAST_DAYS);
}

int main(int argc, char **argv)
{
    if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        usage(argv[0]);
        return 0;
    }
    unsigned days = 3;
    if (argc > 1) {
        if (sscanf(argv[1], "%u", &days) != 1 || days < 1 ||
            days > TUYA_WEATHER_MAX_FORECAST_DAYS) {
            fprintf(stderr, "DAYS must be 1..%d.\n", TUYA_WEATHER_MAX_FORECAST_DAYS);
            return 1;
        }
    }

    iot_client_t *client = NULL;
    int rc = demo_client_open(&client);
    if (rc != OPRT_OK) return 1;

    printf("=== weather demo ===\n");
    printf("devid          ");
    demo_print_masked_devid(client->devid);
    printf("\n");

    /* Static storage: both snapshots are several KB and must not sit on an
     * embedded stack (the header says so). */
    static tuya_weather_current_t  current;
    static tuya_weather_forecast_t forecast;
    tuya_weather_location_t        loc;
    iot_atop_rejection_t           rej;

    int64_t t0 = demo_now_ms(client);
    rc = tuya_weather_get_current(client, TUYA_WEATHER_TIME_GMT, &current, &loc, &rej);
    long ms = (long)(demo_now_ms(client) - t0);
    if (rc == OPRT_OK) {
        print_current(&current, &loc, ms);
    } else {
        printf("\n-- current conditions failed after %ld ms --\n", ms);
        demo_print_rejection(rc, &rej);
    }

    memset(&loc, 0, sizeof(loc));
    memset(&rej, 0, sizeof(rej));
    t0 = demo_now_ms(client);
    rc = tuya_weather_get_forecast(client, (uint8_t)days, TUYA_WEATHER_TIME_LOCAL,
                                   &forecast, &loc, &rej);
    ms = (long)(demo_now_ms(client) - t0);
    if (rc == OPRT_OK) {
        print_forecast(&forecast, &loc, ms);
    } else {
        printf("\n-- forecast failed after %ld ms --\n", ms);
        demo_print_rejection(rc, &rej);
    }

    demo_client_close(client);
    return 0;
}
