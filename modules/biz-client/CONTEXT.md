# Business Client

Typed device-side cloud services over the IoT Client's public ATOP generic call
(`iot_atop_call_json()`). The CMake target is `tuya_biz_client`; the public
headers are `tuya_biz_client.h`, `tuya_ai_role.h`, `tuya_weather.h` and
`tuya_dynamic_config.h`. This module has no platform UI, storage, background
tasks, MQTT loop, or RTC Session ownership.

## Language

- **Business Client**: `tuya_biz_client_t`, a lightweight wrapper borrowing one
  activated IoT Client and its PAL while holding the display request language
  for AI role APIs (`tuya_ai_role.h`). Being phased out for newer stateless
  services (`tuya_weather.h`, `tuya_dynamic_config.h`), which accept
  `iot_client_t *` directly.
- **Role template**: cloud-provided read-only role. Editing creates a custom
  role with `needBind=true`; the template itself is never overwritten.
- **Custom role**: an editable role. Updating it does not change the device's
  current role binding. Only custom roles may be submitted for deletion.
- **Role binding**: the device's cloud-selected role, queried independently
  from its available role lists. It is not the user-device binding.
- **Reply language**: `useLangCode`. Keep its full cloud code, including any
  dialect suffix. It is distinct from `requestLang`, the label language.
- **Timbre**: a selectable TTS voice (`voiceId` from the market list,
  `useTimbreId` when editing a role).
- **Time reference**: the server UTC reference and timezone/DST rule fetched to
  discipline a local clock, not a live "what time is it" query. The module
  returns the reference; the app owns UTC and the device clock.
- **Timezone rule**: the standard UTC offset plus daylight-saving windows. Sent
  incrementally, so an absent rule means "unchanged", not "no timezone".
- **Acknowledge**: the `ack_id` sent back once the rule is stored. Until it
  arrives the cloud re-sends the rule; afterwards an unchanged rule is
  suppressed for a while. Sent only after persistence — the mechanism exists to
  spare the device's flash, so acking first defeats it.
- **Weather snapshot**: a caller-owned struct (`tuya_weather_current_t` or
  `tuya_weather_forecast_t`) filled in place with no heap ownership. Current
  conditions and daily forecast are mutually exclusive modes of
  `thing.weather.get` v2.0, so each entry point issues one ATOP request.
- **Forecast series**: the `.0..N-1` daily sequence returned when `w.date.N` is
  requested; index `0` is today.
- **Presence bitmap**: the `present` bitmask on `tuya_weather_current_t` and
  `tuya_weather_day_t` distinguishing "omitted by cloud" from a valid zero
  reading (such as `uvi`, `co`, or `temperature`).
- **Weather location**: optional `c.*` device-registration echo (`city`, `area`,
  `ad_region_code`), requested only when `include_location` is true.
- **Named wrapper** and **Generic call** retain the IoT Client's meanings.

## Contracts

- Public APIs are synchronous. The app owns scheduling and serializes use
  with client teardown. No request is automatically retried; template creation
  may have succeeded on a timeout, so query before resubmitting.
- Memory comes from the borrowed IoT PAL. cJSON uses the SDK-wide allocator
  installed by `iot_init`; never install a second set of hooks here.
- Heap-allocated output lists (`tuya_ai_role.h`) must be freed with the same
  live Business Client; snapshot-based services (`tuya_weather.h`,
  `tuya_dynamic_config.h`) return no heap and have no free function. Query
  outputs must be empty on entry; failures leave no partially parsed output.
- Preserve `OPRT_ATOP_BUSINESS_ERROR` and the cloud rejection code/message.
  An accepted envelope is not enough: each result must match the operation's
  shape. Empty lists are valid; absent/null results and false acknowledgements
  are invalid. IDs and strings are never silently truncated.
- No RTC TCP Client dependency. The app verifies when a new role affects its
  next Event and decides if a new Session is required.

Decisions:
- [ATOP business services remain separate](docs/adr/0001-business-services-use-public-atop.md)
- [New business services take `iot_client_t *` directly over `iot_atop_call_json()`](docs/adr/0002-new-business-services-take-iot-client-directly.md)
