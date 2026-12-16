#include "iot_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *stream, const char *program)
{
    fprintf(stream,
            "Usage: %s <uuid> <auth_key> <product_key> [region [prod|pre [timeZoneId]]]\n"
            "  TUYA_CA_FILE       Trusted PEM bundle (default: /etc/ssl/cert.pem)\n"
            "  TUYA_TIME_ZONE_ID  Used when timeZoneId is omitted\n"
            "  region             AY (default), AZ, UE, EU, WE, IN, or SG\n"
            "  environment        prod (default) or pre\n"
            "  timeZoneId         IANA time zone ID, for example Asia/Shanghai\n",
            program);
}

static bool parse_region(const char *name, iot_region_t *region)
{
    static const char *const names[] = {
        [AY] = "AY", [AZ] = "AZ", [UEAZ] = "UE", [EU] = "EU",
        [WEAZ] = "WE", [IN] = "IN", [SG] = "SG",
    };

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (names[i] && strcmp(name, names[i]) == 0) {
            *region = (iot_region_t)i;
            return true;
        }
    }
    return false;
}

static bool copy_required(char *out, size_t capacity, const char *value)
{
    if (!value || !value[0] || strlen(value) >= capacity) {
        return false;
    }
    strcpy(out, value);
    return true;
}

static char *load_ca(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        return NULL;
    }

    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    char *pem = NULL;
    if (size > 0 && fseek(file, 0, SEEK_SET) == 0) {
        pem = malloc((size_t)size + 1);
        if (pem) {
            pem[size] = '\0';
            if (fread(pem, 1, (size_t)size, file) != (size_t)size ||
                !strstr(pem, "-----BEGIN CERTIFICATE-----")) {
                free(pem);
                pem = NULL;
            }
        }
    }
    fclose(file);
    return pem;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        usage(stdout, argv[0]);
        return EXIT_SUCCESS;
    }
    if (argc < 4 || argc > 7) {
        usage(stderr, argv[0]);
        return EXIT_FAILURE;
    }

    iot_on_boarding_config_t config = {
        .env = PROD,
        .region = AY,
        .mqtt_disable_auto_connect = true,
        .time_zone_id = argc == 7 ? argv[6] : getenv("TUYA_TIME_ZONE_ID"),
    };
    if (argc >= 5 && !parse_region(argv[4], &config.region)) {
        fprintf(stderr, "Unknown region: %s\n", argv[4]);
        usage(stderr, argv[0]);
        return EXIT_FAILURE;
    }
    if (argc >= 6) {
        if (strcmp(argv[5], "pre") == 0) {
            config.env = PRE;
        } else if (strcmp(argv[5], "prod") != 0) {
            fprintf(stderr, "Unknown environment: %s\n", argv[5]);
            usage(stderr, argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (config.env == PRE && config.region == SG) {
        fputs("The SG data centre is available in production only.\n", stderr);
        return EXIT_FAILURE;
    }
    if (!copy_required(config.uuid, sizeof(config.uuid), argv[1]) ||
        !copy_required(config.authkey, sizeof(config.authkey), argv[2]) ||
        !copy_required(config.product_key, sizeof(config.product_key), argv[3])) {
        fputs("Provide a valid device UUID, Auth Key, and product identifier.\n", stderr);
        return EXIT_FAILURE;
    }

    const char *ca_path = getenv("TUYA_CA_FILE");
    if (!ca_path || !ca_path[0]) {
        ca_path = "/etc/ssl/cert.pem";
    }
    char *ca = load_ca(ca_path);
    if (!ca) {
        fprintf(stderr, "Could not load a CA certificate PEM bundle from %s\n", ca_path);
        return EXIT_FAILURE;
    }
    config.cacert = ca;

    if (iot_init_default() != OPRT_OK) {
        fputs("Could not initialize the IoT SDK.\n", stderr);
        free(ca);
        return EXIT_FAILURE;
    }

    iot_client_t *client = iot_client_init_on_boarding_without_token(&config);
    if (!client) {
        fputs("OpenSDK Activation failed.\n", stderr);
        free(ca);
        return EXIT_FAILURE;
    }

    printf("OpenSDK Activation succeeded for device %s\n", client->devid);
    iot_client_deinit(client);
    free(ca);
    return EXIT_SUCCESS;
}
