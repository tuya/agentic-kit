#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "cJSON.h"
#include "iot_client.h"

/* The SDK accepts two region bytes, up to 63 token bytes, and four secret bytes. */
#define ACTIVATION_TOKEN_MAX 69

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;

    char *text = NULL;
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size > 0 && fseek(file, 0, SEEK_SET) == 0) {
        text = malloc((size_t)size + 1);
        if (text && fread(text, 1, (size_t)size, file) != (size_t)size) {
            free(text);
            text = NULL;
        }
        if (text) text[size] = '\0';
    }
    fclose(file);
    return text;
}

static bool select_region(const char *code, iot_region_t *region)
{
    static const struct {
        const char *code;
        iot_region_t region;
    } regions[] = {
        {"AY", AY}, {"AZ", AZ}, {"UE", UEAZ}, {"EU", EU},
        {"WE", WEAZ}, {"IN", IN}, {"SG", SG},
    };
    for (size_t i = 0; i < sizeof(regions) / sizeof(regions[0]); ++i) {
        if (strcmp(code, regions[i].code) == 0) {
            *region = regions[i].region;
            return true;
        }
    }
    return false;
}

static bool copy_required(char *out, size_t capacity, const char *value)
{
    if (!value || !value[0] || strlen(value) >= capacity) return false;
    strcpy(out, value);
    return true;
}

static const char *read_string(const cJSON *object, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static iot_client_t *init_from_cloud_result(const char *path, const char *code, const char *ca)
{
    iot_client_config_t config = {
        .env = PROD,
        .cacert = ca,
        .mqtt_disable_auto_connect = true,
        .skip_version_report = true,
    };
    if (!select_region(code, &config.region)) {
        fprintf(stderr, "Expected a region code from AY, AZ, UE, EU, WE, IN, or SG\n");
        return NULL;
    }

    char *text = read_file(path);
    cJSON *response = text ? cJSON_ParseWithOpts(text, NULL, true) : NULL;
    free(text);
    const cJSON *result = cJSON_GetObjectItemCaseSensitive(response, "result");
    iot_client_t *client = NULL;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(response, "success")) && cJSON_IsObject(result) &&
        copy_required(config.devid, sizeof(config.devid), read_string(result, "device_id")) &&
        copy_required(config.secret_key, sizeof(config.secret_key), read_string(result, "sec_key")) &&
        copy_required(config.local_key, sizeof(config.local_key), read_string(result, "local_key"))) {
        config.schema = read_string(result, "schema");
        config.schema_id = read_string(result, "schema_id");
        client = iot_client_init(&config);
    } else {
        fprintf(stderr, "Expected a successful Activation response with complete device credentials\n");
    }
    cJSON_Delete(response);
    return client;
}

/* Publish a complete, private credential file without replacing an existing one. */
static bool write_result(const char *path, const iot_client_t *client)
{
    cJSON *response = cJSON_CreateObject();
    cJSON *result = cJSON_AddObjectToObject(response, "result");
    char *text = NULL;
    if (result && cJSON_AddBoolToObject(response, "success", true) &&
        cJSON_AddStringToObject(result, "device_id", client->devid) &&
        cJSON_AddStringToObject(result, "sec_key", client->secret_key) &&
        cJSON_AddStringToObject(result, "local_key", client->local_key) &&
        cJSON_AddStringToObject(result, "schema_id", client->schema_id) &&
        cJSON_AddStringToObject(result, "schema", client->schema ? client->schema : "")) {
        text = cJSON_PrintUnformatted(response);
    }
    cJSON_Delete(response);
    if (!text) return false;

    size_t capacity = strlen(path) + sizeof(".XXXXXX");
    char *temporary = malloc(capacity);
    bool written = false;
    if (temporary) {
        snprintf(temporary, capacity, "%s.XXXXXX", path);
        int fd = mkstemp(temporary);
        if (fd >= 0) {
            FILE *file = fdopen(fd, "w");
            if (file) {
                bool complete = fputs(text, file) >= 0 && fputc('\n', file) != EOF &&
                                fflush(file) == 0 && fsync(fd) == 0;
                if (fclose(file) == 0 && complete) written = link(temporary, path) == 0;
            } else {
                close(fd);
            }
            unlink(temporary);
        }
        free(temporary);
    }
    cJSON_free(text);
    return written;
}

static bool prompt_device_auth_key(char *authkey, size_t capacity)
{
    int fd = isatty(STDIN_FILENO) ? STDIN_FILENO : STDERR_FILENO;
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0 && (flags & O_ACCMODE) != O_WRONLY && tcgetpgrp(fd) == getpgrp()) {
        fd = dup(fd);
    } else {
        fd = open("/dev/tty", O_RDONLY | O_NOCTTY);
    }
    if (fd < 0) return false;

    struct termios original;
    if (tcgetpgrp(fd) != getpgrp() || tcgetattr(fd, &original) != 0) {
        close(fd);
        return false;
    }

    struct termios hidden = original;
    /* Read cancel keys as input so the terminal mode is restored before exit. */
    hidden.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG);
    hidden.c_cc[VMIN] = 1;
    hidden.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSAFLUSH, &hidden) != 0) {
        close(fd);
        return false;
    }

    fputs("Device factory Auth Key: ", stderr);
    fflush(stderr);
    size_t length = 0;
    unsigned char key;
    ssize_t count;
    while ((count = read(fd, &key, 1)) == 1) {
        if (key == '\b' || key == '\177') {
            if (length > 0) {
                --length;
                fputs("\b \b", stderr);
            }
        } else {
            if (key < ' ' || length == capacity - 1) break;
            authkey[length++] = (char)key;
            fputc('*', stderr);
        }
        fflush(stderr);
    }
    authkey[length] = '\0';
    bool restored = tcsetattr(fd, TCSAFLUSH, &original) == 0;
    fputc('\n', stderr);
    close(fd);
    return restored && length > 0 && count == 1 && (key == '\n' || key == '\r');
}

static iot_client_t *activate_with_token(const char *uuid, const char *product_key,
                                         const char *output_path, const char *ca)
{
    iot_on_boarding_config_t config = {
        .env = PROD,
        .cacert = ca,
        .mqtt_disable_auto_connect = true,
    };
    if (!copy_required(config.uuid, sizeof(config.uuid), uuid) ||
        !copy_required(config.product_key, sizeof(config.product_key), product_key)) {
        fprintf(stderr, "Set a valid UUID and product key\n");
        return NULL;
    }
    if (access(output_path, F_OK) == 0) {
        fprintf(stderr, "Activation output file already exists\n");
        return NULL;
    }

    char token[ACTIVATION_TOKEN_MAX + 3];
    if (!fgets(token, sizeof(token), stdin)) {
        fprintf(stderr, "No device Activation token received on standard input\n");
        return NULL;
    }
    size_t size = strcspn(token, "\r\n");
    token[size] = '\0';
    if (size < 7 || size > ACTIVATION_TOKEN_MAX) {
        fprintf(stderr, "Expected the combined region, Activation token, and secret\n");
        return NULL;
    }

    /* The token producer may still need the terminal to read its project credentials. */
    const char *authkey = getenv("TUYA_DEVICE_AUTH_KEY");
    bool authkey_ready = authkey && authkey[0]
        ? copy_required(config.authkey, sizeof(config.authkey), authkey)
        : prompt_device_auth_key(config.authkey, sizeof(config.authkey));
    if (!authkey_ready) {
        fprintf(stderr, "Provide the device factory Auth Key interactively or set TUYA_DEVICE_AUTH_KEY\n");
        return NULL;
    }

    iot_client_t *client = iot_client_init_on_boarding_with_token(&config, token);
    if (client && !write_result(output_path, client)) {
        fprintf(stderr, "Could not save the Activation result to %s\n", output_path);
        iot_client_deinit(client);
        return NULL;
    }
    if (client) printf("Saved Activation result for region %.2s\n", token);
    return client;
}

int main(int argc, char **argv)
{
    bool init_mode = argc == 5 && strcmp(argv[1], "init") == 0;
    bool token_mode = argc == 6 && strcmp(argv[1], "token") == 0;
    if (!init_mode && !token_mode) {
        fprintf(stderr, "Usage:\n"
                "  %s init <region> <ca.pem> <activation.json>\n"
                "  %s token <ca.pem> <uuid> <product_key> <new_activation.json>\n"
                "Token mode reads the combined Activation token from stdin, then prompts for\n"
                "the factory Auth Key if TUYA_DEVICE_AUTH_KEY is unset.\n", argv[0], argv[0]);
        return argc == 2 && strcmp(argv[1], "--help") == 0 ? 0 : 1;
    }

    char *ca = read_file(argv[init_mode ? 3 : 2]);
    if (!ca || iot_init_default() != OPRT_OK) {
        fprintf(stderr, "Could not load the CA bundle or initialize the SDK\n");
        free(ca);
        return 1;
    }

    iot_client_t *client = init_mode ? init_from_cloud_result(argv[4], argv[2], ca)
                                     : activate_with_token(argv[3], argv[4], argv[5], ca);
    if (!client) {
        fprintf(stderr, "Device initialization failed\n");
        free(ca);
        return 1;
    }
    int ret = iot_client_connect(client);
    if (ret == OPRT_OK) printf("MQTT connected for device %s\n", client->devid);
    else fprintf(stderr, "Device MQTT connection failed (%d)\n", ret);
    iot_client_deinit(client);
    free(ca);
    return ret == OPRT_OK ? 0 : 1;
}
