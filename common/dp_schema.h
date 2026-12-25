#ifndef AGENTIC_KIT_DP_SCHEMA_H
#define AGENTIC_KIT_DP_SCHEMA_H

/* Shared by BLE Pairing and the IoT registry. Neither module needs to link
 * against the other. A schema is usable only when every DP is representable. */
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static inline bool dp_schema_integer(const cJSON *number)
{
    return cJSON_IsNumber(number) && number->valuedouble == number->valueint;
}

static inline const char *dp_schema_type(const cJSON *item)
{
    const cJSON *prop = cJSON_GetObjectItemCaseSensitive(item, "property");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(prop, "type");
    /* "obj" describes the transfer category. Simplified schemas and raw DPs
     * can supply the data type directly. */
    return cJSON_GetStringValue(type ? type : cJSON_GetObjectItemCaseSensitive(item, "type"));
}

static inline bool dp_schema_unique_fields(const cJSON *object)
{
    const cJSON *field;
    cJSON_ArrayForEach(field, object) {
        for (const cJSON *prev = object->child; prev != field; prev = prev->next) {
            if (!strcmp(prev->string, field->string)) return false;
        }
    }
    return true;
}

static inline bool dp_schema_valid_entry(const cJSON *item)
{
    const cJSON *prop = cJSON_GetObjectItemCaseSensitive(item, "property");
    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(item, "mode");
    if (!dp_schema_unique_fields(item) ||
        (prop && (!cJSON_IsObject(prop) || !dp_schema_unique_fields(prop)))) return false;
    if (mode && (!cJSON_IsString(mode) || (strcmp(mode->valuestring, "ro") &&
        strcmp(mode->valuestring, "rw") && strcmp(mode->valuestring, "wr")))) return false;

    const char *type = dp_schema_type(item);
    if (!type || (strcmp(type, "bool") && strcmp(type, "value") && strcmp(type, "string") &&
                  strcmp(type, "raw") && strcmp(type, "enum") && strcmp(type, "bitmap"))) return false;

    const cJSON *category = cJSON_GetObjectItemCaseSensitive(item, "type");
    if (category && (!cJSON_IsString(category) ||
        (strcmp(category->valuestring, "obj") && strcmp(category->valuestring, type)))) return false;

    /* Reject misplaced constraints instead of silently ignoring them. */
    const char *const keys[] = {"min", "max", "scale", "step", "maxlen", "range"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        if (cJSON_GetObjectItemCaseSensitive(item, keys[i])) return false;
    }
    const cJSON *min = cJSON_GetObjectItemCaseSensitive(prop, "min");
    const cJSON *max = cJSON_GetObjectItemCaseSensitive(prop, "max");
    const cJSON *step = cJSON_GetObjectItemCaseSensitive(prop, "step");
    const cJSON *scale = cJSON_GetObjectItemCaseSensitive(prop, "scale");
    const cJSON *limit = cJSON_GetObjectItemCaseSensitive(prop, "maxlen");
    if ((min && !dp_schema_integer(min)) || (max && !dp_schema_integer(max)) ||
        (min && max && min->valueint > max->valueint) ||
        (step && (!dp_schema_integer(step) || step->valueint <= 0)) ||
        (scale && (!dp_schema_integer(scale) || scale->valueint < 0)) ||
        (limit && (!dp_schema_integer(limit) || limit->valueint <= 0 ||
                   (!strcmp(type, "bitmap") && limit->valueint > 32)))) return false;

    const cJSON *range = cJSON_GetObjectItemCaseSensitive(prop, "range");
    if (strcmp(type, "enum")) return !range;
    if (!cJSON_IsArray(range) || !range->child) return false;
    const cJSON *label;
    cJSON_ArrayForEach(label, range) {
        if (!cJSON_IsString(label) || !label->valuestring[0]) return false;
        for (const cJSON *prev = range->child; prev != label; prev = prev->next) {
            if (!strcmp(prev->valuestring, label->valuestring)) return false;
        }
    }
    return true;
}

/* Caller owns the returned array. Validate IDs before allocating a registry. */
static inline cJSON *dp_schema_parse(const char *schema)
{
    if (!schema || !*schema) return NULL;
    cJSON *root = cJSON_ParseWithOpts(schema, NULL, true);
    if (!cJSON_IsArray(root) || !root->child) goto invalid;
    uint8_t seen[32] = {0};
    const cJSON *entry;
    cJSON_ArrayForEach(entry, root) {
        if (!cJSON_IsObject(entry)) goto invalid;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(entry, "id");
        if (!dp_schema_integer(id) || id->valueint < 1 || id->valueint > 255) goto invalid;
        unsigned index = (unsigned)id->valueint / 8;
        uint8_t bit = (uint8_t)(1u << (id->valueint % 8));
        if ((seen[index] & bit) || !dp_schema_valid_entry(entry)) goto invalid;
        seen[index] |= bit;
    }
    return root;
invalid:
    cJSON_Delete(root);
    return NULL;
}

#endif
