# New business services take `iot_client_t *` directly over `iot_atop_call_json()`

Status: accepted.

## Context

`tuya_biz_client_t` was introduced for AI role management (`tuya_ai_role.h`),
which shares a `requestLang` across queries and returns heap-allocated lists
that must be freed through the same client's PAL.

Newer business services in `modules/biz-client` — weather (`tuya_weather.h`)
and device dynamic configuration (`tuya_dynamic_config.h`) — need neither
`requestLang` nor heap-allocated output lists: their outputs are caller-owned
snapshots filled in place. Requiring callers to allocate and manage a
`tuya_biz_client_t` wrapper solely to borrow `iot_client_t *` adds lifecycle
ceremony with no state to hold.

In addition, `iot_atop_call_json()` now accepts a `cJSON` object, injects the
body timestamp from the same PAL UTC read used to sign the URL, and returns a
parsed `cJSON` result, replacing the private serialization/parsing bridge that
`biz_client.c` previously maintained over `iot_atop_call()`.

## Decision

- New typed business services in `modules/biz-client` accept `iot_client_t *`
  directly as their first parameter (named `client`) and call
  `iot_atop_call_json()` directly.
- `tuya_biz_client_t` remains supported for `tuya_ai_role.h` so existing AI
  role callers stay compatible, and is being phased out for new services.

## Consequences

- Callers of weather and dynamic configuration need only an activated
  `iot_client_t *`; there is no separate create/destroy step.
- Contract tests for stateless services compile against the public ATOP
  boundary without depending on `biz_client.c`.
- `tuya_biz_client_t` remains scoped to `tuya_ai_role.h` until a future major
  revision retires or unifies it.
