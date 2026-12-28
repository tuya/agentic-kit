/*
 * Data Point (DP) management layer implementation.
 *
 * Public API: include/iot_dp.h. Internal hooks: src/iot_dp_internal.h.
 * Design: see ~/.claude/plans/file-...-iot-stateful-eclipse.md.
 *
 * All dynamic memory goes through client->pal->malloc/free (or pal_strdup);
 * all DP state is serialized by a single recursive PAL mutex held in the
 * per-client iot_dp_context. cJSON allocations use the global pal hooks set in
 * iot_init(). Uplink uses the IoT client's encrypted MQTT publish queue.
 */

#include "iot_dp.h"
#include "iot_dp_internal.h"
#include "iot_client_message.h"
#include "iot_internal.h"  /* pal_strdup, log_*, IOT_DEFAULT_PORT, DP publish gate */
#include "atop.h"                  /* atop_schema_newest_get */
#include "iot_dns.h"               /* iot_region_to_host (via resolve helper) */
#include "cJSON.h"
#include "mbedtls/base64.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/* ---- Tuya MQTT protocol numbers (centralised here on purpose) ---- */
#define DP_PROTO_REPORT  4   /* uplink   DP report (device -> cloud) */
#define DP_PROTO_DOWN    5   /* downlink DP set    (cloud -> device) */

/* Derived from AGENTIC_KIT_MQTT_MAX_PACKET_SIZE (include/iot_client_config_defaults.h)
 * so the DP publish gate follows the knob automatically. DP_PV23_OVERHEAD mirrors the
 * private PV23_OVERHEAD in iot_client_message.c (AAD 12 + IV 12 + TAG 16) -- crypto
 * geometry, not a knob. */
#define DP_MQTT_MAX_PAYLOAD     AGENTIC_KIT_MQTT_MAX_PACKET_SIZE
#define DP_PV23_OVERHEAD        40

typedef struct {
    uint8_t       id;
    iot_dp_type_t type;
    int32_t       vmin, vmax;      /* value range (enforced) */
    size_t        maxlen;          /* string/raw max bytes, bitmap max bits (0 = unbounded) */
    char        **enum_range;      /* enum labels (owned) */
    size_t        enum_count;
    bool          dirty;
    bool          has_value;
    bool          read_only;
    iot_dp_value_t cur;            /* cur.value.string/raw.data point into str_buf/raw_buf */
    char         *str_buf;         /* owned string storage */
    uint8_t      *raw_buf;         /* owned raw storage */
    size_t        raw_len;
} iot_dp_entry_t;

struct iot_dp_context {
    void           *mutex;         /* recursive */
    iot_dp_entry_t *entries;
    size_t          entry_count;
    iot_dp_callback_t            dp_cb;     void *dp_cb_user;
    iot_schema_update_callback_t schema_cb; void *schema_cb_user;
    iot_dp_save_callback_t       save_cb;   void *save_cb_user;
};

/* dp_storage in iot_client_t holds this struct inline; fail the build if it grows past it. */
_Static_assert(sizeof(struct iot_dp_context) <= IOT_DP_CONTEXT_STORAGE,
               "iot_dp_context outgrew IOT_DP_CONTEXT_STORAGE (bump it in iot_client.h)");

typedef enum { DP_SEL_ALL, DP_SEL_DIRTY, DP_SEL_ONE } dp_sel_t;

/* ============================================================================
 * Small helpers
 * ============================================================================ */

static iot_dp_entry_t *dp_find(struct iot_dp_context *ctx, uint8_t id)
{
    for (size_t i = 0; i < ctx->entry_count; i++) {
        if (ctx->entries[i].id == id) return &ctx->entries[i];
    }
    return NULL;
}

static void dp_entry_free_buffers(const pal_t *pal, iot_dp_entry_t *e)
{
    if (e->str_buf) { pal->free(e->str_buf); e->str_buf = NULL; }
    if (e->raw_buf) { pal->free(e->raw_buf); e->raw_buf = NULL; }
    e->raw_len = 0;
}

static void dp_entries_free(const pal_t *pal, iot_dp_entry_t *entries, size_t count)
{
    if (!entries) return;
    for (size_t i = 0; i < count; i++) {
        dp_entry_free_buffers(pal, &entries[i]);
        if (entries[i].enum_range) {
            for (size_t j = 0; j < entries[i].enum_count; j++) {
                pal->free(entries[i].enum_range[j]);
            }
            pal->free(entries[i].enum_range);
        }
    }
    pal->free(entries);
}

static struct iot_dp_context *dp_ensure_context(iot_client_t *client)
{
    if (!client) return NULL;
    if (client->dp) return client->dp;

    const pal_t *pal = client->pal;
    struct iot_dp_context *ctx = (struct iot_dp_context *)client->dp_storage;
    memset(ctx, 0, sizeof(*ctx));
    ctx->mutex = pal->mutex_create();
    if (!ctx->mutex) {
        IOT_LOGE("dp: mutex creation failed");
        return NULL;   /* dp_storage is inline; nothing to free */
    }
    client->dp = ctx;
    return ctx;
}

/* base64 encode raw bytes -> NUL-terminated pal-allocated string. */
static char *dp_base64_encode(const pal_t *pal, const uint8_t *data, size_t len)
{
    const uint8_t *src = data ? data : (const uint8_t *)"";
    size_t olen = 0;
    mbedtls_base64_encode(NULL, 0, &olen, src, len);   /* olen = required size (incl NUL) */
    if (olen == 0) olen = 1;
    char *out = (char *)pal->malloc(olen);
    if (!out) {
        IOT_LOGE("dp: base64 encode alloc failed (%zu bytes)", olen);
        return NULL;
    }
    if (mbedtls_base64_encode((unsigned char *)out, olen, &olen, src, len) != 0) {
        pal->free(out);
        return NULL;
    }
    out[olen] = '\0';
    return out;
}

/* base64 decode string -> pal-allocated buffer. *out may be NULL when empty. */
static int dp_base64_decode(const pal_t *pal, const char *b64, uint8_t **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    if (!b64 || b64[0] == '\0') return OPRT_OK;
    size_t slen = strlen(b64);
    size_t olen = 0;
    /* Size query. On invalid base64 mbedtls returns an error WITHOUT setting olen,
     * so the old "ignore the return, check olen==0" path silently accepted garbage
     * as an empty value. Reject anything that is not valid base64. */
    int q = mbedtls_base64_decode(NULL, 0, &olen, (const uint8_t *)b64, slen);
    if (q != 0 && q != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) return OPRT_DP_TYPE_MISMATCH;
    if (olen == 0) return OPRT_OK;   /* validly decodes to empty */
    uint8_t *buf = (uint8_t *)pal->malloc(olen);
    if (!buf) return OPRT_MALLOC_FAILED;
    int rt = mbedtls_base64_decode(buf, olen, &olen, (const uint8_t *)b64, slen);
    if (rt != 0) {
        pal->free(buf);
        return OPRT_DP_TYPE_MISMATCH;
    }
    *out = buf;
    *out_len = olen;
    return OPRT_OK;
}

/* ============================================================================
 * Schema parsing & registry rebuild
 * ============================================================================ */

static bool dp_type_from_str(const char *s, iot_dp_type_t *out)
{
    if (!s) return false;
    if      (strcmp(s, "bool")   == 0) *out = IOT_DP_TYPE_BOOL;
    else if (strcmp(s, "value")  == 0) *out = IOT_DP_TYPE_VALUE;
    else if (strcmp(s, "string") == 0) *out = IOT_DP_TYPE_STRING;
    else if (strcmp(s, "enum")   == 0) *out = IOT_DP_TYPE_ENUM;
    else if (strcmp(s, "raw")    == 0) *out = IOT_DP_TYPE_RAW;
    else if (strcmp(s, "bitmap") == 0) *out = IOT_DP_TYPE_BITMAP;
    else return false;
    return true;
}

static bool dp_schema_integer(const cJSON *number)
{
    return cJSON_IsNumber(number) && number->valuedouble == number->valueint;
}

static const char *dp_schema_type(const cJSON *item)
{
    const cJSON *prop = cJSON_GetObjectItemCaseSensitive(item, "property");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(prop, "type");
    /* "obj" describes the transfer category. Simplified schemas and raw DPs
     * can supply the data type directly. */
    return cJSON_GetStringValue(type ? type : cJSON_GetObjectItemCaseSensitive(item, "type"));
}

static bool dp_schema_unique_fields(const cJSON *object)
{
    const cJSON *field;
    cJSON_ArrayForEach(field, object) {
        for (const cJSON *prev = object->child; prev != field; prev = prev->next) {
            if (!strcmp(prev->string, field->string)) return false;
        }
    }
    return true;
}

static bool dp_schema_valid_entry(const cJSON *item)
{
    const cJSON *prop = cJSON_GetObjectItemCaseSensitive(item, "property");
    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(item, "mode");
    if (!dp_schema_unique_fields(item) ||
        (prop && (!cJSON_IsObject(prop) || !dp_schema_unique_fields(prop)))) return false;
    if (mode && (!cJSON_IsString(mode) || (strcmp(mode->valuestring, "ro") &&
        strcmp(mode->valuestring, "rw") && strcmp(mode->valuestring, "wr")))) return false;

    const char *type = dp_schema_type(item);
    iot_dp_type_t type_id;
    if (!dp_type_from_str(type, &type_id)) return false;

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
                   (type_id == IOT_DP_TYPE_BITMAP && limit->valueint > 32)))) return false;

    const cJSON *range = cJSON_GetObjectItemCaseSensitive(prop, "range");
    if (type_id != IOT_DP_TYPE_ENUM) return !range;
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

static bool dp_mark_id_seen(uint8_t *seen, uint8_t id)
{
    uint8_t bit = (uint8_t)(1u << (id % 8));
    if (seen[id / 8] & bit) return false;
    seen[id / 8] |= bit;
    return true;
}

/* Caller owns the returned array. Returns NULL for a NULL, empty or invalid
 * schema; every id in the result is an integer in 1..255 and unique. */
static cJSON *dp_schema_parse_json(const char *schema)
{
    if (!schema || !*schema) return NULL;
    cJSON *root = cJSON_ParseWithOpts(schema, NULL, true);
    if (!cJSON_IsArray(root) || !root->child) goto invalid;
    uint8_t seen[32] = {0};
    const cJSON *entry;
    cJSON_ArrayForEach(entry, root) {
        if (!cJSON_IsObject(entry)) goto invalid;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(entry, "id");
        if (!dp_schema_integer(id) || id->valueint < 1 || id->valueint > 255 ||
            !dp_mark_id_seen(seen, (uint8_t)id->valueint) ||
            !dp_schema_valid_entry(entry)) goto invalid;
    }
    return root;
invalid:
    cJSON_Delete(root);
    return NULL;
}

static int dp_parse_schema(const pal_t *pal, const char *schema,
                            iot_dp_entry_t **entries_out, size_t *count_out)
{
    *entries_out = NULL;
    *count_out = 0;
    cJSON *root = dp_schema_parse_json(schema);
    if (!root) return OPRT_DP_SCHEMA_PARSE_FAILED;
    int n = cJSON_GetArraySize(root);

    iot_dp_entry_t *entries = (iot_dp_entry_t *)pal->malloc(sizeof(iot_dp_entry_t) * (size_t)n);
    if (!entries) {
        IOT_LOGE("dp: alloc schema entries failed (%d DPs)", n);
        cJSON_Delete(root);
        return OPRT_MALLOC_FAILED;
    }
    memset(entries, 0, sizeof(iot_dp_entry_t) * (size_t)n);

    size_t idx = 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, root) {
        const cJSON *prop = cJSON_GetObjectItemCaseSensitive(item, "property");
        iot_dp_type_t type;
        if (!dp_type_from_str(dp_schema_type(item), &type)) {
            dp_entries_free(pal, entries, idx);
            cJSON_Delete(root);
            return OPRT_DP_SCHEMA_PARSE_FAILED;
        }
        iot_dp_entry_t *e = &entries[idx];
        e->id = (uint8_t)cJSON_GetObjectItemCaseSensitive(item, "id")->valueint;
        e->type  = type;
        e->cur.type = type;
        const char *mode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "mode"));
        e->read_only = mode && !strcmp(mode, "ro");
        const cJSON *min = cJSON_GetObjectItemCaseSensitive(prop, "min");
        const cJSON *max = cJSON_GetObjectItemCaseSensitive(prop, "max");
        const cJSON *limit = cJSON_GetObjectItemCaseSensitive(prop, "maxlen");
        e->vmin = min ? min->valueint : INT32_MIN;
        e->vmax = max ? max->valueint : INT32_MAX;
        e->maxlen = limit ? (size_t)limit->valueint : 0;
        if (type == IOT_DP_TYPE_ENUM) {
            const cJSON *range = cJSON_GetObjectItemCaseSensitive(prop, "range");
            size_t count = (size_t)cJSON_GetArraySize(range);
            e->enum_range = pal->malloc(sizeof(char *) * count);
            if (!e->enum_range) goto alloc_failed;
            const cJSON *rv;
            cJSON_ArrayForEach(rv, range) {
                char *label = pal_strdup(pal, rv->valuestring);
                if (!label) goto alloc_failed;
                e->enum_range[e->enum_count++] = label;
            }
        }
        idx++;
    }
    cJSON_Delete(root);

    *entries_out = entries;
    *count_out = idx;
    return OPRT_OK;

alloc_failed:
    IOT_LOGE("dp: could not allocate schema enum range");
    dp_entries_free(pal, entries, idx + 1);
    cJSON_Delete(root);
    return OPRT_MALLOC_FAILED;
}

int iot_dp_rebuild(iot_client_t *client)
{
    struct iot_dp_context *ctx = dp_ensure_context(client);
    if (!ctx) return OPRT_MALLOC_FAILED;
    const pal_t *pal = client->pal;

    /* Build the new registry OUTSIDE the lock, then swap under it. */
    size_t new_count = 0;
    iot_dp_entry_t *new_entries = NULL;
    int rc = dp_parse_schema(pal, client->schema, &new_entries, &new_count);
    if (rc != OPRT_OK) return rc;

    pal->mutex_lock(ctx->mutex);
    iot_dp_entry_t *old_entries = ctx->entries;
    size_t          old_count   = ctx->entry_count;
    ctx->entries     = new_entries;
    ctx->entry_count = new_count;
    pal->mutex_unlock(ctx->mutex);

    dp_entries_free(pal, old_entries, old_count);
    IOT_LOGI("dp: registry rebuilt (%zu DPs)", new_count);
    return OPRT_OK;
}

/* ============================================================================
 * Validation + store (must be called with the lock held)
 * ============================================================================ */

static int dp_validate(const iot_dp_entry_t *e, const iot_dp_value_t *v)
{
    if (e->type != v->type) return OPRT_DP_TYPE_MISMATCH;
    switch (e->type) {
    case IOT_DP_TYPE_VALUE:
        if (v->value.integer < e->vmin || v->value.integer > e->vmax)
            return OPRT_DP_VALUE_OUT_OF_RANGE;
        break;
    case IOT_DP_TYPE_STRING:
        if (!v->value.string) return OPRT_DP_TYPE_MISMATCH;
        if (e->maxlen > 0 && strlen(v->value.string) > e->maxlen)
            return OPRT_DP_VALUE_OUT_OF_RANGE;
        break;
    case IOT_DP_TYPE_ENUM:
        if (v->value.enum_index < 0 || (size_t)v->value.enum_index >= e->enum_count)
            return OPRT_DP_VALUE_OUT_OF_RANGE;
        break;
    case IOT_DP_TYPE_RAW:
        if (!v->value.raw.data && v->value.raw.len > 0) return OPRT_DP_TYPE_MISMATCH;
        if (e->maxlen > 0 && v->value.raw.len > e->maxlen)
            return OPRT_DP_VALUE_OUT_OF_RANGE;
        break;
    case IOT_DP_TYPE_BITMAP:
        if (e->maxlen > 0 && e->maxlen < 32 && (v->value.bitmap >> e->maxlen) != 0)
            return OPRT_DP_VALUE_OUT_OF_RANGE;
        break;
    case IOT_DP_TYPE_BOOL:
    default:
        break;
    }
    return OPRT_OK;
}

/* Deep-copy a (pre-validated) value into the entry's current slot. */
static int dp_store(const pal_t *pal, iot_dp_entry_t *e, const iot_dp_value_t *v)
{
    switch (e->type) {
    case IOT_DP_TYPE_BOOL:
        e->cur.value.boolean = v->value.boolean;
        break;
    case IOT_DP_TYPE_VALUE:
        e->cur.value.integer = v->value.integer;
        break;
    case IOT_DP_TYPE_ENUM:
        e->cur.value.enum_index = v->value.enum_index;
        break;
    case IOT_DP_TYPE_BITMAP:
        e->cur.value.bitmap = v->value.bitmap;
        break;
    case IOT_DP_TYPE_STRING: {
        char *copy = pal_strdup(pal, v->value.string ? v->value.string : "");
        if (!copy) {
            IOT_LOGE("dp: string value alloc failed for dp %u", (unsigned)e->id);
            return OPRT_MALLOC_FAILED;
        }
        if (e->str_buf) pal->free(e->str_buf);
        e->str_buf = copy;
        e->cur.value.string = e->str_buf;
        break;
    }
    case IOT_DP_TYPE_RAW: {
        uint8_t *copy = NULL;
        if (v->value.raw.len > 0) {
            copy = (uint8_t *)pal->malloc(v->value.raw.len);
            if (!copy) {
                IOT_LOGE("dp: raw value alloc failed for dp %u (%zu bytes)", (unsigned)e->id, v->value.raw.len);
                return OPRT_MALLOC_FAILED;
            }
            memcpy(copy, v->value.raw.data, v->value.raw.len);
        }
        if (e->raw_buf) pal->free(e->raw_buf);
        e->raw_buf = copy;
        e->raw_len = v->value.raw.len;
        e->cur.value.raw.data = e->raw_buf;
        e->cur.value.raw.len  = e->raw_len;
        break;
    }
    }
    e->cur.type   = e->type;
    e->has_value  = true;
    return OPRT_OK;
}

/* Apply a typed value (lock held). Schema "mode" is not enforced: the device may
 * set/report any DP, and downlink may set any DP. */
static int dp_apply_value(const pal_t *pal, iot_dp_entry_t *e,
                          const iot_dp_value_t *v, bool mark_dirty)
{
    if (!e) return OPRT_DP_INVALID_ID;
    int rt = dp_validate(e, v);
    if (rt != OPRT_OK) return rt;
    rt = dp_store(pal, e, v);
    if (rt != OPRT_OK) return rt;
    if (mark_dirty) e->dirty = true;
    return OPRT_OK;
}

static int dp_enum_index_for_label(const iot_dp_entry_t *entry, const char *label)
{
    for (size_t i = 0; i < entry->enum_count; i++) {
        if (strcmp(entry->enum_range[i], label) == 0) return (int)i;
    }
    return -1;
}

/* Decode against the current schema (lock held). STRING borrows from jv.
 * On success the caller frees any decoded RAW buffer with the PAL. */
static int dp_decode_json_value(const pal_t *pal, const iot_dp_entry_t *e,
                                const cJSON *jv, iot_dp_value_t *v)
{
    v->type = e->type;
    switch (e->type) {
    case IOT_DP_TYPE_BOOL:
        if (!cJSON_IsBool(jv)) return OPRT_DP_TYPE_MISMATCH;
        v->value.boolean = cJSON_IsTrue(jv);
        break;
    case IOT_DP_TYPE_VALUE: {
        if (!cJSON_IsNumber(jv)) return OPRT_DP_TYPE_MISMATCH;
        /* Check the original number before narrowing, since cJSON's valueint
         * can clamp or truncate a value outside the schema's bounds. */
        double d = jv->valuedouble;
        if (d < (double)e->vmin || d > (double)e->vmax) return OPRT_DP_VALUE_OUT_OF_RANGE;
        v->value.integer = (int32_t)d;
        break;
    }
    case IOT_DP_TYPE_STRING:
        if (!cJSON_IsString(jv)) return OPRT_DP_TYPE_MISMATCH;
        v->value.string = jv->valuestring;
        break;
    case IOT_DP_TYPE_ENUM:
        if (cJSON_IsString(jv)) {
            int found = dp_enum_index_for_label(e, jv->valuestring);
            if (found < 0) return OPRT_DP_VALUE_OUT_OF_RANGE;
            v->value.enum_index = found;
        } else if (cJSON_IsNumber(jv)) {
            v->value.enum_index = jv->valueint;
        } else {
            return OPRT_DP_TYPE_MISMATCH;
        }
        break;
    case IOT_DP_TYPE_RAW: {
        if (!cJSON_IsString(jv)) return OPRT_DP_TYPE_MISMATCH;
        uint8_t *raw;
        int rt = dp_base64_decode(pal, jv->valuestring, &raw, &v->value.raw.len);
        if (rt != OPRT_OK) return rt;
        v->value.raw.data = raw;
        break;
    }
    case IOT_DP_TYPE_BITMAP: {
        if (!cJSON_IsNumber(jv)) return OPRT_DP_TYPE_MISMATCH;
        double d = jv->valuedouble;
        if (!(d >= 0.0 && d <= (double)UINT32_MAX)) return OPRT_DP_VALUE_OUT_OF_RANGE;
        uint32_t mask = (uint32_t)d;
        if ((double)mask != d) return OPRT_DP_TYPE_MISMATCH;
        v->value.bitmap = mask;
        break;
    }
    }
    return OPRT_OK;
}

/* check_only validates a persisted value without storing it (lock held). */
static int dp_apply_json(const pal_t *pal, iot_dp_entry_t *e, const cJSON *jv, bool check_only)
{
    if (!e) return OPRT_DP_INVALID_ID;

    iot_dp_value_t v = {0};
    int rt = dp_decode_json_value(pal, e, jv, &v);
    if (rt != OPRT_OK) return rt;

    rt = check_only ? dp_validate(e, &v) : dp_apply_value(pal, e, &v, /*dirty*/false);
    if (v.type == IOT_DP_TYPE_RAW && v.value.raw.data) pal->free((void *)v.value.raw.data);
    return rt;
}

/* ============================================================================
 * JSON builders
 * ============================================================================ */

/* Add the entry's current value to a dps object, keyed by decimal id (lock held).
 * Returns OPRT_OK, or OPRT_MALLOC_FAILED if any cJSON insertion or base64 encode
 * fails — so callers abort the build instead of emitting a silently truncated
 * report/snapshot. */
static int dp_add_value(cJSON *dps, const char *key, const iot_dp_entry_t *e, const pal_t *pal)
{
    switch (e->type) {
    case IOT_DP_TYPE_BOOL:
        if (!cJSON_AddBoolToObject(dps, key, e->cur.value.boolean)) return OPRT_MALLOC_FAILED;
        break;
    case IOT_DP_TYPE_VALUE:
        if (!cJSON_AddNumberToObject(dps, key, (double)e->cur.value.integer)) return OPRT_MALLOC_FAILED;
        break;
    case IOT_DP_TYPE_STRING:
        if (!cJSON_AddStringToObject(dps, key, e->cur.value.string ? e->cur.value.string : ""))
            return OPRT_MALLOC_FAILED;
        break;
    case IOT_DP_TYPE_ENUM: {
        int ix = e->cur.value.enum_index;
        cJSON *added = (e->enum_range && ix >= 0 && (size_t)ix < e->enum_count && e->enum_range[ix])
                     ? cJSON_AddStringToObject(dps, key, e->enum_range[ix])
                     : cJSON_AddNumberToObject(dps, key, (double)ix);
        if (!added) return OPRT_MALLOC_FAILED;
        break;
    }
    case IOT_DP_TYPE_RAW: {
        char *b64 = dp_base64_encode(pal, e->raw_buf, e->raw_len);
        if (!b64) return OPRT_MALLOC_FAILED;
        cJSON *added = cJSON_AddStringToObject(dps, key, b64);
        pal->free(b64);
        if (!added) return OPRT_MALLOC_FAILED;
        break;
    }
    case IOT_DP_TYPE_BITMAP:
        if (!cJSON_AddNumberToObject(dps, key, (double)e->cur.value.bitmap)) return OPRT_MALLOC_FAILED;
        break;
    }
    return OPRT_OK;
}

/* Build a persistence snapshot of the known non-raw DPs (lock held).
 * The returned JSON is PAL-owned. */
static char *dp_build_state_json_for(const pal_t *pal, struct iot_dp_context *ctx)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON *dps = cJSON_CreateObject();
    if (!dps) { cJSON_Delete(root); return NULL; }
    if (!cJSON_AddItemToObject(root, "dps", dps)) { cJSON_Delete(dps); cJSON_Delete(root); return NULL; }

    for (size_t i = 0; i < ctx->entry_count; i++) {
        iot_dp_entry_t *e = &ctx->entries[i];
        if (!e->has_value || e->type == IOT_DP_TYPE_RAW) continue;
        char key[8];
        snprintf(key, sizeof(key), "%u", (unsigned)e->id);
        if (dp_add_value(dps, key, e, pal) != OPRT_OK) { cJSON_Delete(root); return NULL; }
    }

    /* cJSON's allocator is the pal allocator (cJSON_InitHooks in iot_init), so the
     * printed string is already pal-owned -- return it directly; callers free it
     * via pal->free. Avoids a second malloc + copy per state build. */
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

static char *dp_build_state_json(iot_client_t *client)
{
    return dp_build_state_json_for(client->pal, client->dp);
}

/* Build a {"protocol":3,"t":..,"data":{"dps":{...}}} report (lock held). */
static char *dp_build_report_json(iot_client_t *client, dp_sel_t sel, uint8_t one_id, size_t *count_out)
{
    struct iot_dp_context *ctx = client->dp;
    const pal_t *pal = client->pal;
    *count_out = 0;

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddNumberToObject(root, "protocol", DP_PROTO_REPORT);
    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);
    cJSON_AddNumberToObject(root, "t", (double)timestamp);
    cJSON *data = cJSON_CreateObject();
    if (!data) { cJSON_Delete(root); return NULL; }
    if (!cJSON_AddItemToObject(root, "data", data)) { cJSON_Delete(data); cJSON_Delete(root); return NULL; }
    cJSON *dps = cJSON_CreateObject();
    if (!dps) { cJSON_Delete(root); return NULL; }
    if (!cJSON_AddItemToObject(data, "dps", dps)) { cJSON_Delete(dps); cJSON_Delete(root); return NULL; }

    size_t cnt = 0;
    for (size_t i = 0; i < ctx->entry_count; i++) {
        iot_dp_entry_t *e = &ctx->entries[i];
        if (!e->has_value) continue;
        if (sel == DP_SEL_DIRTY && !e->dirty) continue;
        if (sel == DP_SEL_ONE && e->id != one_id) continue;
        char key[8];
        snprintf(key, sizeof(key), "%u", (unsigned)e->id);
        if (dp_add_value(dps, key, e, pal) != OPRT_OK) { cJSON_Delete(root); return NULL; }
        cnt++;
    }

    /* cJSON allocs via the pal allocator -- return the printed string directly
     * (caller frees via pal->free); avoids a second malloc + copy per report. */
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!s) return NULL;
    if (cnt > 0 && timestamp == 0) {
        /* Only a nonempty report carries a timestamp to the cloud. Empty
         * batches are discarded by the caller without publishing. */
        IOT_LOGW("dp: report carries t=0; PAL reports UTC unavailable");
    }
    *count_out = cnt;
    return s;
}

/* Build the current snapshot under the lock, then fire the save callback OUTSIDE it. */
static void dp_fire_save(iot_client_t *client)
{
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    iot_dp_save_callback_t cb = ctx->save_cb;
    void *user = ctx->save_cb_user;
    char *json = cb ? dp_build_state_json(client) : NULL;
    pal->mutex_unlock(ctx->mutex);

    if (cb && json) cb(json, user);
    if (json) pal->free(json);
}

/* ============================================================================
 * Public: callback registration
 * ============================================================================ */

int iot_dp_set_callback(iot_client_t *client, iot_dp_callback_t cb, void *user_data)
{
    if (!client) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = dp_ensure_context(client);
    if (!ctx) return OPRT_UNINITIALIZED;
    client->pal->mutex_lock(ctx->mutex);
    ctx->dp_cb = cb;
    ctx->dp_cb_user = user_data;
    client->pal->mutex_unlock(ctx->mutex);
    return OPRT_OK;
}

int iot_dp_set_schema_update_callback(iot_client_t *client, iot_schema_update_callback_t cb, void *user_data)
{
    if (!client) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = dp_ensure_context(client);
    if (!ctx) return OPRT_UNINITIALIZED;
    client->pal->mutex_lock(ctx->mutex);
    ctx->schema_cb = cb;
    ctx->schema_cb_user = user_data;
    client->pal->mutex_unlock(ctx->mutex);
    return OPRT_OK;
}

int iot_dp_set_save_callback(iot_client_t *client, iot_dp_save_callback_t cb, void *user_data)
{
    if (!client) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = dp_ensure_context(client);
    if (!ctx) return OPRT_UNINITIALIZED;
    client->pal->mutex_lock(ctx->mutex);
    ctx->save_cb = cb;
    ctx->save_cb_user = user_data;
    client->pal->mutex_unlock(ctx->mutex);
    return OPRT_OK;
}

/* ============================================================================
 * Public: local state
 * ============================================================================ */

int iot_dp_set(iot_client_t *client, uint8_t dp_id, const iot_dp_value_t *value)
{
    if (!client || !value) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    int rt = dp_apply_value(pal, dp_find(ctx, dp_id), value, /*dirty*/true);
    pal->mutex_unlock(ctx->mutex);

    if (rt == OPRT_OK) dp_fire_save(client);
    return rt;
}

int iot_dp_get_schema_info(iot_client_t *client, uint8_t dp_id,
                           iot_dp_type_t *type, bool *read_only)
{
    if (!client || !type || !read_only) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_DP_INVALID_ID;

    const pal_t *pal = client->pal;
    pal->mutex_lock(ctx->mutex);
    const iot_dp_entry_t *entry = dp_find(ctx, dp_id);
    int rc = OPRT_DP_INVALID_ID;
    if (entry) {
        *type = entry->type;
        *read_only = entry->read_only;
        rc = OPRT_OK;
    }
    pal->mutex_unlock(ctx->mutex);
    return rc;
}

int iot_dp_get(iot_client_t *client, uint8_t dp_id, iot_dp_value_t *out)
{
    if (!client || !out) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    iot_dp_entry_t *e = dp_find(ctx, dp_id);
    int rt;
    if (!e)               rt = OPRT_DP_INVALID_ID;
    else if (!e->has_value) rt = OPRT_INVALID_RESULT;
    else { *out = e->cur; rt = OPRT_OK; }
    pal->mutex_unlock(ctx->mutex);
    return rt;
}

/* ============================================================================
 * Public: reporting (uplink)
 * ============================================================================ */

typedef struct {
    iot_client_t *client;
    size_t count;
    uint8_t ids[];
} dp_pending_report_t;

static void dp_restore_report_dirty(iot_client_t *client, const uint8_t *ids, size_t count)
{
    const pal_t *pal = client->pal;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return;
    pal->mutex_lock(ctx->mutex);
    for (size_t i = 0; i < count; i++) {
        iot_dp_entry_t *entry = dp_find(ctx, ids[i]);
        if (entry) entry->dirty = true;
    }
    pal->mutex_unlock(ctx->mutex);
}

static void dp_report_sent(bool sent, void *user_data)
{
    dp_pending_report_t *report = user_data;
    if (!sent) dp_restore_report_dirty(report->client, report->ids, report->count);
    report->client->pal->free(report);
}

/* Queue a pre-built report, retaining its dirty bits for send failure or teardown. */
static int dp_publish_report(iot_client_t *client, char *json, const uint8_t *ids, size_t count)
{
    const pal_t *pal = client->pal;
    dp_pending_report_t *report = NULL;
    size_t jl = strlen(json);
    int result;
    if (jl + DP_PV23_OVERHEAD > DP_MQTT_MAX_PAYLOAD) {
        IOT_LOGE("dp: report payload too large (%zu bytes, max %d) — split via iot_dp_report",
                  jl, DP_MQTT_MAX_PAYLOAD - DP_PV23_OVERHEAD);
        result = OPRT_DP_PAYLOAD_TOO_LARGE;
    } else if (count == 0) {
        result = iot_client_publish(client, (const uint8_t *)json, jl);
    } else {
        report = pal->malloc(sizeof(*report) + count * sizeof(report->ids[0]));
        if (report) {
            report->client = client;
            report->count = count;
            memcpy(report->ids, ids, count);
            result = iot_client_message_publish_with_sent_callback(client, (const uint8_t *)json, jl,
                                                                   dp_report_sent, report);
        } else {
            result = OPRT_MALLOC_FAILED;
        }
    }
    pal->free(json);
    if (result != OPRT_OK && count) {
        pal->free(report);
        dp_restore_report_dirty(client, ids, count);
    }
    return result;
}

int iot_dp_report(iot_client_t *client, uint8_t dp_id, const iot_dp_value_t *value)
{
    if (!client || !value) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    /* Keep the value dirty if building the report fails. */
    iot_dp_entry_t *entry = dp_find(ctx, dp_id);
    int rt = dp_apply_value(pal, entry, value, /*dirty*/true);
    char *json = NULL;
    size_t cnt = 0;
    if (rt == OPRT_OK) {
        json = dp_build_report_json(client, DP_SEL_ONE, dp_id, &cnt);
        if (!json) rt = OPRT_MALLOC_FAILED;
        else entry->dirty = false;
    }
    pal->mutex_unlock(ctx->mutex);

    if (rt != OPRT_OK) {
        if (json) pal->free(json);
        return rt;
    }

    /* Value changed in the cache regardless of publish outcome -> notify save. */
    dp_fire_save(client);

    return dp_publish_report(client, json, &dp_id, 1);
}

static int dp_report_impl(iot_client_t *client, dp_sel_t sel)
{
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    /* Ids whose dirty bit we optimistically clear before publishing, so a publish
     * failure can roll them back. (DP ids are 0..255, so at most 256 entries.) */
    uint8_t cleared[256];
    size_t  ncleared = 0;

    pal->mutex_lock(ctx->mutex);
    if (!ctx->entry_count) {
        pal->mutex_unlock(ctx->mutex);
        return OPRT_DP_INVALID_ID;
    }
    size_t cnt = 0;
    char *json = dp_build_report_json(client, sel, 0, &cnt);
    /* Clear the dirty bits we are about to publish, under the SAME lock that built
     * the payload, recording them for rollback. A concurrent iot_dp_set during the
     * unlocked publish below then re-dirties independently and is never lost —
     * unlike a blanket post-publish clear, which would discard that update. */
    if (json && cnt > 0) {
        for (size_t i = 0; i < ctx->entry_count; i++) {
            iot_dp_entry_t *e = &ctx->entries[i];
            if (!e->has_value || !e->dirty) continue;
            if (ncleared < sizeof(cleared)) cleared[ncleared++] = e->id;
            e->dirty = false;
        }
    }
    pal->mutex_unlock(ctx->mutex);

    if (!json) return OPRT_MALLOC_FAILED;            /* build alloc failure (was masked as OK) */
    if (cnt == 0) { pal->free(json); return OPRT_OK; } /* nothing dirty / nothing known: no-op */

    return dp_publish_report(client, json, cleared, ncleared);
}

int iot_dp_report_all_dirty(iot_client_t *client)
{
    if (!client) return OPRT_INVALID_PARAMETER;
    return dp_report_impl(client, DP_SEL_DIRTY);
}

int iot_dp_report_all(iot_client_t *client)
{
    if (!client) return OPRT_INVALID_PARAMETER;
    return dp_report_impl(client, DP_SEL_ALL);
}

/* ============================================================================
 * Public: persistence mechanism
 * ============================================================================ */

int iot_dp_dump_json(iot_client_t *client, char **out_json)
{
    if (!client || !out_json) return OPRT_INVALID_PARAMETER;
    *out_json = NULL;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    if (!ctx->entry_count) {
        pal->mutex_unlock(ctx->mutex);
        return OPRT_DP_INVALID_ID;
    }
    char *json = dp_build_state_json(client);
    pal->mutex_unlock(ctx->mutex);

    if (!json) return OPRT_MALLOC_FAILED;
    *out_json = json;
    return OPRT_OK;
}

int iot_dp_validate_json(iot_client_t *client, const char *dp_state_json)
{
    if (!client || !dp_state_json) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    cJSON *root = cJSON_Parse(dp_state_json);
    if (!root) {
        IOT_LOGW("dp: validate JSON parse failed");
        return OPRT_DP_SCHEMA_PARSE_FAILED;
    }
    cJSON *dps = cJSON_GetObjectItem(root, "dps");
    if (!cJSON_IsObject(dps)) {
        cJSON_Delete(root);
        return OPRT_INVALID_PARAMETER;
    }

    int rt = OPRT_OK;
    pal->mutex_lock(ctx->mutex);
    if (!ctx->entry_count) {
        pal->mutex_unlock(ctx->mutex);
        cJSON_Delete(root);
        return OPRT_DP_INVALID_ID;
    }
    cJSON *kv = NULL;
    cJSON_ArrayForEach(kv, dps) {
        if (!kv->string) continue;
        int id = atoi(kv->string);
        if (id < 0 || id > 255) { rt = OPRT_DP_INVALID_ID; break; }
        rt = dp_apply_json(pal, dp_find(ctx, (uint8_t)id), kv, /*check_only*/true);
        if (rt != OPRT_OK) {
            IOT_LOGW("dp: validate dp %d failed (%d)", id, rt);
            break;
        }
    }
    pal->mutex_unlock(ctx->mutex);

    cJSON_Delete(root);
    return rt;
}

static int dp_parse_canonical_id(const char *key, uint8_t *id)
{
    if (!key || key[0] < '1' || key[0] > '9') return OPRT_INVALID_PARAMETER;
    char *end;
    unsigned long value = strtoul(key, &end, 10);
    if (value > UINT8_MAX) return OPRT_DP_INVALID_ID;
    if (*end != '\0') return OPRT_INVALID_PARAMETER;
    *id = (uint8_t)value;
    return OPRT_OK;
}

static int dp_restore_json(iot_client_t *client, const char *dp_state_json, bool strict)
{
    if (!client || !dp_state_json) return OPRT_INVALID_PARAMETER;
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    cJSON *root = cJSON_ParseWithOpts(dp_state_json, NULL, strict);
    if (!root) {
        IOT_LOGW("dp: restore JSON parse failed");
        return OPRT_DP_SCHEMA_PARSE_FAILED;
    }
    cJSON *dps = cJSON_GetObjectItem(root, "dps");
    if (!cJSON_IsObject(dps)) {
        cJSON_Delete(root);
        return OPRT_INVALID_PARAMETER;
    }

    pal->mutex_lock(ctx->mutex);
    if (!ctx->entry_count) {
        pal->mutex_unlock(ctx->mutex);
        cJSON_Delete(root);
        return OPRT_DP_INVALID_ID;
    }
    int result = OPRT_OK;
    uint8_t seen[32] = {0};
    cJSON *kv = NULL;
    cJSON_ArrayForEach(kv, dps) {
        if (!kv->string) continue;
        uint8_t id;
        if (strict) {
            if (dp_parse_canonical_id(kv->string, &id) != OPRT_OK) {
                result = OPRT_DP_INVALID_ID;
                break;
            }
            if (!dp_mark_id_seen(seen, id)) {
                result = OPRT_INVALID_PARAMETER;
                break;
            }
        } else {
            int parsed = atoi(kv->string);
            if (parsed < 0 || parsed > UINT8_MAX) continue;
            id = (uint8_t)parsed;
        }
        int rt = dp_apply_json(pal, dp_find(ctx, id), kv, /*check_only*/false);
        if (rt != OPRT_OK) {
            IOT_LOGW("dp: restore dp %d skipped (%d)", id, rt);
            if (strict) {
                result = rt;
                break;
            }
        }
    }
    pal->mutex_unlock(ctx->mutex);

    cJSON_Delete(root);
    return result;
}

int iot_dp_restore_json(iot_client_t *client, const char *dp_state_json)
{
    return dp_restore_json(client, dp_state_json, false);
}

int iot_dp_restore_json_strict(iot_client_t *client, const char *dp_state_json)
{
    return dp_restore_json(client, dp_state_json, true);
}

/* ============================================================================
 * Public: schema upgrade
 * ============================================================================ */

/* Fill value-less entries. The caller serializes access to a live registry. */
static int dp_seed_defaults(const pal_t *pal, iot_dp_entry_t *entries, size_t count)
{
    int result = OPRT_OK;
    for (size_t i = 0; i < count; i++) {
        iot_dp_entry_t *e = &entries[i];
        if (e->has_value) continue;

        iot_dp_value_t v = {.type = e->type};
        switch (e->type) {
        case IOT_DP_TYPE_VALUE:
            v.value.integer = 0;
            if (e->vmin > 0) v.value.integer = e->vmin;
            else if (e->vmax < 0) v.value.integer = e->vmax;
            break;
        case IOT_DP_TYPE_STRING:
            v.value.string = "";
            break;
        case IOT_DP_TYPE_BOOL:
            v.value.boolean = false;
            break;
        case IOT_DP_TYPE_ENUM:
            v.value.enum_index = 0;
            break;
        case IOT_DP_TYPE_RAW:
            v.value.raw.data = NULL;
            v.value.raw.len = 0;
            break;
        case IOT_DP_TYPE_BITMAP:
            v.value.bitmap = 0;
            break;
        }
        int rc = dp_validate(e, &v);
        if (rc == OPRT_OK) rc = dp_store(pal, e, &v);
        if (rc == OPRT_OK) e->dirty = true;
        else result = rc;
    }
    return result;
}

/* Copy compatible current values into the candidate with their dirty bits.
 * An enum label keeps its meaning even when its index moves. */
static int dp_preserve_upgrade_values(const pal_t *pal, struct iot_dp_context *active,
                                      iot_dp_entry_t *entries, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        iot_dp_entry_t *entry = &entries[i];
        const iot_dp_entry_t *old = dp_find(active, entry->id);
        if (!old || !old->has_value || old->type != entry->type) continue;

        iot_dp_value_t value = old->cur;
        if (entry->type == IOT_DP_TYPE_ENUM) {
            int old_index = value.value.enum_index;
            if (old_index < 0 || (size_t)old_index >= old->enum_count) continue;
            value.value.enum_index = dp_enum_index_for_label(entry, old->enum_range[old_index]);
        }
        if (dp_validate(entry, &value) != OPRT_OK) continue;

        int rc = dp_store(pal, entry, &value);
        if (rc != OPRT_OK) return rc;
        entry->dirty = old->dirty;
    }
    return OPRT_OK;
}

int iot_dp_install_schema_upgrade(iot_client_t *client, char *schema)
{
    if (!client || !schema) return OPRT_INVALID_PARAMETER;
    const pal_t *pal = client->pal;
    iot_dp_entry_t *entries = NULL;
    size_t count = 0;
    int rc = dp_parse_schema(pal, schema, &entries, &count);
    if (rc != OPRT_OK) return rc;

    /* Take the current values and commit under the same lock so a concurrent
     * write cannot be lost between preparing the registry and installing it. */
    struct iot_dp_context *ctx = client->dp;
    if (ctx) {
        pal->mutex_lock(ctx->mutex);
        rc = dp_preserve_upgrade_values(pal, ctx, entries, count);
    }
    if (rc == OPRT_OK) rc = dp_seed_defaults(pal, entries, count);
    if (rc != OPRT_OK) goto failed;

    if (!ctx) {
        ctx = dp_ensure_context(client);
        if (!ctx) {
            rc = OPRT_MALLOC_FAILED;
            goto failed;
        }
        pal->mutex_lock(ctx->mutex);
    }

    char *previous_schema = client->schema;
    iot_dp_entry_t *previous_entries = ctx->entries;
    size_t previous_count = ctx->entry_count;
    client->schema = schema;
    ctx->entries = entries;
    ctx->entry_count = count;
    iot_schema_update_callback_t cb = ctx->schema_cb;
    void *user = ctx->schema_cb_user;
    pal->mutex_unlock(ctx->mutex);

    pal->free(previous_schema);
    dp_entries_free(pal, previous_entries, previous_count);
    IOT_LOGI("dp: schema upgrade installed (%zu DPs)", count);
    if (cb) cb(client->schema_id, schema, user);
    return OPRT_OK;

failed:
    if (ctx) pal->mutex_unlock(ctx->mutex);
    dp_entries_free(pal, entries, count);
    return rc;
}

int iot_dp_schema_check_update(iot_client_t *client)
{
    if (!client) return OPRT_INVALID_PARAMETER;
    const pal_t *pal = client->pal;
    if (client->schema_id[0] == '\0') {
        IOT_LOGW("dp: schema_id is empty; cannot check for schema update");
        return OPRT_INVALID_PARAMETER;
    }

    char host[64] = {0};
    uint16_t port = IOT_DEFAULT_PORT;
    iot_client_resolve_atop_host(client, host, sizeof(host), &port);

    schema_newest_request_t req = {
        .devid     = client->devid,
        .key       = client->secret_key,
        .schema_id = client->schema_id,
        .version   = "",
        .node_id   = NULL,
        .host      = host[0] ? host : NULL,
        .port      = port,
        .cacert    = client->cacert,
        .cert_bundle_attach = client->cert_bundle_attach,
    };
    schema_newest_response_t resp = {0};
    int rt = atop_schema_newest_get(pal, &req, &resp);
    if (rt != OPRT_OK) {
        IOT_LOGW("dp: schema newest get failed (%d)", rt);
        atop_schema_newest_response_free(pal, &resp);
        return rt;
    }

    if (!resp.updated || !resp.schema) {
        atop_schema_newest_response_free(pal, &resp);
        return OPRT_OK;   /* no newer schema */
    }

    rt = iot_dp_install_schema_upgrade(client, resp.schema);
    if (rt == OPRT_OK) {
        resp.schema = NULL;  /* Ownership moved to the client. */
    } else {
        IOT_LOGW("dp: schema upgrade rejected (%d)", rt);
    }
    atop_schema_newest_response_free(pal, &resp);
    return rt;
}

/* ============================================================================
 * Internal: downlink dispatch
 * ============================================================================ */

/* Deep-copy an entry's current value into caller-owned storage, so it can be handed
 * to dp_cb AFTER the lock is released without aliasing the registry's str_buf/raw_buf
 * (which a concurrent set would free). Pair with dp_value_snapshot_free. On a string/
 * raw alloc failure the snapshot degrades to an empty value rather than a dangling one. */
static void dp_value_snapshot(const pal_t *pal, const iot_dp_entry_t *e, iot_dp_value_t *out)
{
    *out = e->cur;   /* type + scalar union; STRING/RAW pointers fixed up below */
    if (e->type == IOT_DP_TYPE_STRING) {
        out->value.string = pal_strdup(pal, e->cur.value.string ? e->cur.value.string : "");
    } else if (e->type == IOT_DP_TYPE_RAW) {
        uint8_t *cp = NULL;
        if (e->raw_len > 0 && e->raw_buf) {
            cp = (uint8_t *)pal->malloc(e->raw_len);
            if (cp) memcpy(cp, e->raw_buf, e->raw_len);
        }
        out->value.raw.data = cp;
        out->value.raw.len  = cp ? e->raw_len : 0;
    }
}

static void dp_value_snapshot_free(const pal_t *pal, iot_dp_value_t *v)
{
    if (v->type == IOT_DP_TYPE_STRING && v->value.string)
        pal->free((void *)v->value.string);
    else if (v->type == IOT_DP_TYPE_RAW && v->value.raw.data)
        pal->free((void *)v->value.raw.data);
}

int iot_dp_apply_local_batch(iot_client_t *client, const iot_dp_write_t *writes, size_t count)
{
    if (!client || !writes || count == 0 || count > UINT8_MAX) {
        IOT_LOGW("dp: local batch not committed: invalid arguments (count=%zu)", count);
        return OPRT_INVALID_PARAMETER;
    }
    struct iot_dp_context *ctx = client->dp;
    if (!ctx) {
        IOT_LOGW("dp: local batch not committed: DP context uninitialized");
        return OPRT_UNINITIALIZED;
    }

    uint8_t changed[UINT8_MAX];
    uint8_t seen[32] = {0};
    for (size_t i = 0; i < count; ++i) {
        uint8_t id = writes[i].dp_id;
        if (id == 0) return OPRT_DP_INVALID_ID;
        if (!dp_mark_id_seen(seen, id)) {
            IOT_LOGW("dp: local batch rejected: duplicate DP id %u", (unsigned)id);
            return OPRT_INVALID_PARAMETER;
        }
        changed[i] = id;
    }

    const pal_t *pal = client->pal;
    int rt = OPRT_OK;
    size_t nchanged = 0;
    iot_dp_value_t *snap = NULL;
    char *save_json = NULL;
    iot_dp_callback_t cb = NULL;
    iot_dp_save_callback_t save_cb = NULL;
    void *cb_user = NULL, *save_user = NULL;
    struct iot_dp_context staged;
    memset(&staged, 0, sizeof(staged));

    pal->mutex_lock(ctx->mutex);
    if (ctx->entry_count == 0) {
        IOT_LOGW("dp: local batch rejected: no usable schema");
        rt = OPRT_DP_INVALID_ID;
        goto done;
    }
    staged = *ctx;
    staged.entries = pal->malloc(sizeof(*staged.entries) * ctx->entry_count);
    if (!staged.entries) {
        IOT_LOGE("dp: local batch staging allocation failed (entries=%zu, bytes=%zu)",
                 ctx->entry_count, sizeof(*staged.entries) * ctx->entry_count);
        rt = OPRT_MALLOC_FAILED;
        goto done;
    }
    memcpy(staged.entries, ctx->entries, sizeof(*staged.entries) * ctx->entry_count);
    for (size_t i = 0; i < count; ++i) {
        uint8_t id = changed[i];
        iot_dp_entry_t *e = dp_find(&staged, id);
        if (!e) {
            IOT_LOGW("dp: local batch rejected: DP id %u absent from schema", (unsigned)id);
            rt = OPRT_DP_INVALID_ID;
            goto done;
        }
        e->str_buf = NULL;
        e->raw_buf = NULL;
        e->raw_len = 0;
        ++nchanged;
        rt = dp_apply_value(pal, e, &writes[i].value, true);
        if (rt != OPRT_OK) {
            if (rt == OPRT_MALLOC_FAILED)
                IOT_LOGE("dp: local batch DP allocation failed (id=%u, type=%d)", (unsigned)id, e->type);
            else if (rt == OPRT_DP_TYPE_MISMATCH)
                IOT_LOGW("dp: local batch rejected: DP type or value mismatch (id=%u, type=%d)",
                         (unsigned)id, e->type);
            else if (rt == OPRT_DP_VALUE_OUT_OF_RANGE)
                IOT_LOGW("dp: local batch rejected: DP outside schema range or length (id=%u, type=%d)",
                         (unsigned)id, e->type);
            else
                IOT_LOGW("dp: local batch rejected: DP validation failed (id=%u, rc=%d)", (unsigned)id, rt);
            goto done;
        }
        IOT_LOGD("dp: local batch DP staged (id=%u, type=%d)", (unsigned)id, e->type);
    }
    cb = ctx->dp_cb;
    cb_user = ctx->dp_cb_user;
    save_cb = ctx->save_cb;
    save_user = ctx->save_cb_user;
    if (cb) {
        snap = pal->malloc(sizeof(*snap) * count);
        if (!snap) {
            IOT_LOGE("dp: local batch notification snapshot allocation failed (count=%zu, bytes=%zu)",
                     count, sizeof(*snap) * count);
            rt = OPRT_MALLOC_FAILED;
            goto done;
        }
        memset(snap, 0, sizeof(*snap) * count);
        for (size_t i = 0; i < count; ++i) {
            iot_dp_entry_t *e = dp_find(&staged, changed[i]);
            dp_value_snapshot(pal, e, &snap[i]);
            if ((e->type == IOT_DP_TYPE_STRING && !snap[i].value.string) ||
                (e->type == IOT_DP_TYPE_RAW && snap[i].value.raw.len != e->raw_len)) {
                IOT_LOGE("dp: local batch notification value snapshot allocation failed (id=%u, type=%d)",
                         (unsigned)e->id, e->type);
                rt = OPRT_MALLOC_FAILED;
                goto done;
            }
        }
    }
    if (save_cb) {
        save_json = dp_build_state_json_for(pal, &staged);
        if (!save_json) {
            IOT_LOGE("dp: local batch save snapshot allocation failed (count=%zu)", count);
            rt = OPRT_MALLOC_FAILED;
            goto done;
        }
    }
    /* Every fallible operation precedes the commit, including notification
     * snapshots. Move owned buffers without allocating while holding the lock. */
    for (size_t i = 0; i < count; ++i) {
        iot_dp_entry_t *e = dp_find(ctx, changed[i]);
        iot_dp_entry_t *s = dp_find(&staged, changed[i]);
        dp_entry_free_buffers(pal, e);
        e->cur = s->cur;
        e->str_buf = s->str_buf;
        e->raw_buf = s->raw_buf;
        e->raw_len = s->raw_len;
        e->has_value = true;
        e->dirty = true;
        s->str_buf = NULL;
        s->raw_buf = NULL;
    }
done:
    pal->mutex_unlock(ctx->mutex);
    if (staged.entries) {
        for (size_t i = 0; i < nchanged; ++i)
            dp_entry_free_buffers(pal, dp_find(&staged, changed[i]));
        pal->free(staged.entries);
    }
    /* Save the committed batch before an application DP callback can perform
     * another write. Both notifications borrow independent, stable snapshots. */
    if (rt == OPRT_OK) {
        IOT_LOGD("dp: local batch committed (count=%zu, marked_dirty=%zu, save_callback=%d, dp_callback=%d)",
                 count, count, save_cb != NULL, cb != NULL);
        if (save_cb) save_cb(save_json, save_user);
        if (cb) for (size_t i = 0; i < count; ++i) cb(changed[i], &snap[i], cb_user);
    } else {
        IOT_LOGW("dp: local batch not committed (count=%zu, rc=%d)", count, rt);
    }
    if (save_json) pal->free(save_json);
    if (snap) {
        for (size_t i = 0; i < count; ++i) dp_value_snapshot_free(pal, &snap[i]);
        pal->free(snap);
    }
    return rt;
}

bool iot_dp_dispatch_downlink(iot_client_t *client, const char *topic, size_t topic_len,
                              const uint8_t *bytes, size_t len)
{
    (void)topic;
    (void)topic_len;
    struct iot_dp_context *ctx = client ? client->dp : NULL;
    if (!ctx) return false;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    bool empty = ctx->entry_count == 0;
    pal->mutex_unlock(ctx->mutex);
    if (empty) return false;
    if (!bytes || len == 0) return false;

    cJSON *root = cJSON_ParseWithLength((const char *)bytes, len);
    if (!root) return false;

    cJSON *jproto = cJSON_GetObjectItem(root, "protocol");
    if (!cJSON_IsNumber(jproto)) { cJSON_Delete(root); return false; }
    int proto = jproto->valueint;
    cJSON *data = cJSON_GetObjectItem(root, "data");

    bool consumed = false;

    if (proto == DP_PROTO_DOWN) {
        cJSON *dps = cJSON_IsObject(data) ? cJSON_GetObjectItem(data, "dps") : NULL;
        uint8_t changed[256];
        size_t  nchanged = 0;
        iot_dp_callback_t dp_cb = NULL;
        void *dp_user = NULL;

        if (cJSON_IsObject(dps)) {
            iot_dp_value_t *snap = NULL;

            pal->mutex_lock(ctx->mutex);
            cJSON *kv = NULL;
            cJSON_ArrayForEach(kv, dps) {
                if (!kv->string) continue;
                int id = atoi(kv->string);
                if (id < 0 || id > 255) continue;
                int rt = dp_apply_json(pal, dp_find(ctx, (uint8_t)id), kv, /*check_only*/false);
                if (rt == OPRT_OK) {
                    if (nchanged < sizeof(changed)) changed[nchanged++] = (uint8_t)id;
                } else {
                    IOT_LOGW("dp: downlink dp %d rejected (%d)", id, rt);
                }
            }
            dp_cb = ctx->dp_cb;
            dp_user = ctx->dp_cb_user;
            /* Deep-copy the changed values WHILE HOLDING the lock, so the callbacks
             * below (fired after unlock, per the API contract) never dereference
             * registry storage that a concurrent set could free. */
            if (dp_cb && nchanged > 0) {
                snap = (iot_dp_value_t *)pal->malloc(sizeof(iot_dp_value_t) * nchanged);
                if (snap) {
                    for (size_t i = 0; i < nchanged; i++) {
                        iot_dp_entry_t *e = dp_find(ctx, changed[i]);
                        if (e && e->has_value) {
                            dp_value_snapshot(pal, e, &snap[i]);
                        } else {
                            memset(&snap[i], 0, sizeof(snap[i]));
                        }
                    }
                }
            }
            pal->mutex_unlock(ctx->mutex);

            if (dp_cb && snap) {
                for (size_t i = 0; i < nchanged; i++) {
                    dp_cb(changed[i], &snap[i], dp_user);
                    dp_value_snapshot_free(pal, &snap[i]);
                }
                pal->free(snap);
            } else if (dp_cb && nchanged > 0) {
                IOT_LOGW("dp: callback snapshot alloc failed; skipped %zu downlink callbacks", nchanged);
            }
            if (nchanged > 0) dp_fire_save(client);
        }
        consumed = true;
    }

    cJSON_Delete(root);
    return consumed;
}

/* ============================================================================
 * Internal: first-activation defaults
 * ============================================================================ */

int iot_dp_init_defaults(iot_client_t *client)
{
    struct iot_dp_context *ctx = client ? client->dp : NULL;
    if (!ctx) return OPRT_UNINITIALIZED;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    int result = dp_seed_defaults(pal, ctx->entries, ctx->entry_count);
    pal->mutex_unlock(ctx->mutex);
    return result;
}

/* ============================================================================
 * Internal: teardown
 * ============================================================================ */

void iot_dp_deinit(iot_client_t *client)
{
    if (!client || !client->dp) return;
    struct iot_dp_context *ctx = client->dp;
    const pal_t *pal = client->pal;

    pal->mutex_lock(ctx->mutex);
    iot_dp_entry_t *entries = ctx->entries;
    size_t count = ctx->entry_count;
    ctx->entries = NULL;
    ctx->entry_count = 0;
    pal->mutex_unlock(ctx->mutex);

    dp_entries_free(pal, entries, count);
    pal->mutex_destroy(ctx->mutex);
    client->dp = NULL;
}
