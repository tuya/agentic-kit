#include "service_internal.h"
#include "log.h"
#include <string.h>

int tuya_biz_client_create(iot_client_t *iot, const char *lang, tuya_biz_client_t **out)
{
    if (!out) return OPRT_INVALID_PARAMETER;
    *out = NULL;
    if (!iot || !iot->pal || !iot->pal->malloc || !iot->pal->free ||
        (lang && !ak_string_is_nonempty_bounded(lang, sizeof(((tuya_biz_client_t *)0)->request_lang)))) return OPRT_INVALID_PARAMETER;
    tuya_biz_client_t *ctx = iot->pal->malloc(sizeof(*ctx));
    if (!ctx) return OPRT_MALLOC_FAILED;
    memset(ctx, 0, sizeof(*ctx));
    ctx->iot = iot;
    ctx->pal = iot->pal;
    strcpy(ctx->request_lang, lang ? lang : "zh");
    *out = ctx;
    return OPRT_OK;
}

void tuya_biz_client_destroy(tuya_biz_client_t *ctx)
{
    if (ctx) ctx->pal->free(ctx);
}

int biz_prepare(tuya_biz_client_t *ctx, iot_atop_rejection_t *rejection)
{
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    return ctx && ctx->iot && ctx->pal ? OPRT_OK : OPRT_INVALID_PARAMETER;
}

cJSON *biz_query_body(const tuya_biz_client_t *ctx)
{
    cJSON *body = cJSON_CreateObject();
    if (!body || !cJSON_AddStringToObject(body, "requestLang", ctx->request_lang)) {
        cJSON_Delete(body);
        return NULL;
    }
    return body;
}

int biz_copy_string(const cJSON *obj, const char *key, char *out, size_t cap, bool required)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    out[0] = '\0';
    if (!v || cJSON_IsNull(v)) return required ? OPRT_INVALID_RESULT : OPRT_OK;
    if (!cJSON_IsString(v) || strlen(v->valuestring) >= cap ||
        (required && !v->valuestring[0])) return OPRT_INVALID_RESULT;
    strcpy(out, v->valuestring);
    return OPRT_OK;
}
