/**
 * @file demo_support.c
 * @brief Shared plumbing for the business-service demos.
 */

#include "demo_support.h"

#include "tuya_weather.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The CA is caller-owned and must outlive the client; iot_client_t keeps the
 * pointer, so the demo holds the only copy in this one static slot. */
static char *s_ca_pem;

static char *read_file(const char *path, size_t limit)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = NULL;
    long n = 0;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 && (size_t)n <= limit &&
        !fseek(f, 0, SEEK_SET)) {
        buf = malloc((size_t)n + 1);
        if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
            free(buf);
            buf = NULL;
        } else {
            buf[n] = '\0';
        }
    }
    fclose(f);
    return buf;
}

static bool copy_env(char *out, size_t cap, const char *key)
{
    const char *v = getenv(key);
    if (!v || !v[0] || strlen(v) >= cap) return false;
    strcpy(out, v);
    return true;
}

static bool parse_region(const char *name, iot_region_t *out)
{
    static const struct {
        const char  *name;
        iot_region_t value;
    } table[] = {
        { "AY", AY }, { "AZ", AZ }, { "UE", UEAZ }, { "EU", EU },
        { "WE", WEAZ }, { "IN", IN }, { "SG", SG },
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (!strcmp(name, table[i].name)) {
            *out = table[i].value;
            return true;
        }
    }
    return false;
}

int demo_client_open(iot_client_t **out)
{
    *out = NULL;
    const char *ca_file = getenv("TUYA_CA_FILE");
    /* Zero-initialized so every field the demo does not set keeps its default:
     * region/env are 0 (AY/PROD) and the flags are false. */
    iot_client_config_t cfg = { 0 };
    cfg.env = PROD;
    cfg.mqtt_disable_auto_connect = true; /* this tool makes no MQTT connection */
    cfg.skip_version_report = true;       /* never overwrite the real firmware record */

    if (!copy_env(cfg.devid, sizeof(cfg.devid), "TUYA_DEVICE_ID") ||
        !copy_env(cfg.secret_key, sizeof(cfg.secret_key), "TUYA_SECRET_KEY") ||
        !ca_file || !ca_file[0]) {
        fprintf(stderr,
                "Set TUYA_DEVICE_ID, TUYA_SECRET_KEY and TUYA_CA_FILE in the "
                "environment.\n");
        return OPRT_INVALID_PARAMETER;
    }
    const char *region = getenv("TUYA_REGION");
    if (region && region[0] && !parse_region(region, &cfg.region)) {
        fprintf(stderr, "TUYA_REGION must be one of AY AZ UE EU WE IN SG.\n");
        return OPRT_INVALID_PARAMETER;
    }

    s_ca_pem = read_file(ca_file, 128 * 1024);
    if (!s_ca_pem) {
        fprintf(stderr, "Cannot read TUYA_CA_FILE as a PEM file.\n");
        return OPRT_INVALID_PARAMETER;
    }
    cfg.cacert = s_ca_pem;

    int rc = iot_init_default();
    if (rc != OPRT_OK) {
        fprintf(stderr, "iot_init_default failed (%d).\n", rc);
        free(s_ca_pem);
        s_ca_pem = NULL;
        return rc;
    }
    iot_client_t *client = iot_client_init(&cfg);
    if (!client) {
        fprintf(stderr, "iot_client_init failed; check the credentials.\n");
        free(s_ca_pem);
        s_ca_pem = NULL;
        return OPRT_INVALID_PARAMETER;
    }
    *out = client;
    return OPRT_OK;
}

void demo_client_close(iot_client_t *client)
{
    if (client) iot_client_deinit(client);
    free(s_ca_pem);
    s_ca_pem = NULL;
}

int64_t demo_now_ms(const iot_client_t *client)
{
    return client && client->pal ? (int64_t)client->pal->time_ms() : 0;
}

void demo_print_rejection(int rc, const iot_atop_rejection_t *rejection)
{
    if (rc == OPRT_OK) return;
    if (rc == OPRT_ATOP_BUSINESS_ERROR && rejection) {
        printf("  rejected by the cloud: %s (%s)\n", rejection->code,
               rejection->msg[0] ? rejection->msg : "no message");
    } else if (rc == OPRT_UNINITIALIZED) {
        printf("  OPRT_UNINITIALIZED (%d): no credentials, or the PAL UTC clock "
               "is before 2023-11-14 | see the README's clock note.\n", rc);
    } else {
        printf("  failed: OPRT %d\n", rc);
    }
}

void demo_format_utc(char *buf, size_t cap, int64_t epoch_seconds)
{
    /* gmtime_r handles the whole int64 range a time_t can hold on 64-bit hosts;
     * anything outside it, and any pre-1970 value, is reported as "?" rather
     * than formatted from a partially filled struct. */
    time_t t = (time_t)epoch_seconds;
    struct tm tm;
    if (epoch_seconds <= 0 || (int64_t)t != epoch_seconds ||
        !gmtime_r(&t, &tm) || tm.tm_year > 8000) {
        snprintf(buf, cap, "?");
        return;
    }
    snprintf(buf, cap, "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900,
             tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

void demo_format_offset(char *buf, size_t cap, int32_t offset_seconds)
{
    char sign = offset_seconds < 0 ? '-' : '+';
    int32_t abs = offset_seconds < 0 ? -offset_seconds : offset_seconds;
    snprintf(buf, cap, "%c%02d:%02d", sign, (int)(abs / 3600),
             (int)((abs % 3600) / 60));
}

const char *demo_condition_name(int32_t code)
{
    switch (code) {
    case TUYA_WEATHER_CONDITION_HEAVY_RAIN:             return "Heavy rain";
    case TUYA_WEATHER_CONDITION_THUNDERSTORM:           return "Thunderstorm";
    case TUYA_WEATHER_CONDITION_SANDSTORM:              return "Sandstorm";
    case TUYA_WEATHER_CONDITION_LIGHT_SNOW:             return "Light snow";
    case TUYA_WEATHER_CONDITION_SNOW:                   return "Snow";
    case TUYA_WEATHER_CONDITION_FREEZING_FOG:           return "Freezing fog";
    case TUYA_WEATHER_CONDITION_RAINSTORM:              return "Rainstorm";
    case TUYA_WEATHER_CONDITION_ISOLATED_SHOWER:        return "Isolated shower";
    case TUYA_WEATHER_CONDITION_DUST:                   return "Dust";
    case TUYA_WEATHER_CONDITION_THUNDER_AND_LIGHTNING:  return "Thunder and lightning";
    case TUYA_WEATHER_CONDITION_LIGHT_SHOWER:           return "Light shower";
    case TUYA_WEATHER_CONDITION_RAIN:                   return "Rain";
    case TUYA_WEATHER_CONDITION_SLEET:                  return "Sleet";
    case TUYA_WEATHER_CONDITION_DUST_DEVIL:             return "Dust devil";
    case TUYA_WEATHER_CONDITION_ICE_PELLETS:            return "Ice pellets";
    case TUYA_WEATHER_CONDITION_STRONG_SANDSTORM:       return "Strong sandstorm";
    case TUYA_WEATHER_CONDITION_SAND_BLOWING:           return "Sand blowing";
    case TUYA_WEATHER_CONDITION_LIGHT_TO_MODERATE_RAIN: return "Light to moderate rain";
    case TUYA_WEATHER_CONDITION_MOSTLY_CLEAR:           return "Mostly clear";
    case TUYA_WEATHER_CONDITION_SUNNY:                  return "Sunny";
    case TUYA_WEATHER_CONDITION_FOG:                    return "Fog";
    case TUYA_WEATHER_CONDITION_SHOWER:                 return "Shower";
    case TUYA_WEATHER_CONDITION_HEAVY_SHOWER:           return "Heavy shower";
    case TUYA_WEATHER_CONDITION_HEAVY_SNOW:             return "Heavy snow";
    case TUYA_WEATHER_CONDITION_EXTREME_RAINSTORM:      return "Extreme rainstorm";
    case TUYA_WEATHER_CONDITION_BLIZZARD:               return "Blizzard";
    case TUYA_WEATHER_CONDITION_HAIL:                   return "Hail";
    case TUYA_WEATHER_CONDITION_LIGHT_TO_MODERATE_SNOW: return "Light to moderate snow";
    case TUYA_WEATHER_CONDITION_PARTLY_CLOUDY:          return "Partly cloudy";
    case TUYA_WEATHER_CONDITION_LIGHT_SNOW_SHOWER:      return "Light snow shower";
    case TUYA_WEATHER_CONDITION_MODERATE_SNOW:          return "Moderate snow";
    case TUYA_WEATHER_CONDITION_OVERCAST:               return "Overcast";
    case TUYA_WEATHER_CONDITION_NEEDLE_ICE:             return "Needle ice";
    case TUYA_WEATHER_CONDITION_DOWNPOUR:               return "Downpour";
    case TUYA_WEATHER_CONDITION_THUNDERSHOWER_AND_HAIL: return "Thundershower and hail";
    case TUYA_WEATHER_CONDITION_FREEZING_RAIN:          return "Freezing rain";
    case TUYA_WEATHER_CONDITION_SNOW_SHOWER:            return "Snow shower";
    case TUYA_WEATHER_CONDITION_LIGHT_RAIN:             return "Light rain";
    case TUYA_WEATHER_CONDITION_HAZE:                   return "Haze";
    case TUYA_WEATHER_CONDITION_MODERATE_RAIN:          return "Moderate rain";
    case TUYA_WEATHER_CONDITION_CLOUDY:                 return "Cloudy";
    case TUYA_WEATHER_CONDITION_THUNDERSHOWER:          return "Thundershower";
    case TUYA_WEATHER_CONDITION_MODERATE_TO_HEAVY_RAIN: return "Moderate to heavy rain";
    case TUYA_WEATHER_CONDITION_HEAVY_RAIN_TO_RAINSTORM: return "Heavy rain to rainstorm";
    case TUYA_WEATHER_CONDITION_CLEAR:                  return "Clear";
    default:                                            return NULL;
    }
}

void demo_print_masked_devid(const char *devid)
{
    size_t n = devid ? strlen(devid) : 0;
    if (n < 8) {
        printf("(unset or too short)");
        return;
    }
    printf("%.4s****%s", devid, devid + n - 4);
}
