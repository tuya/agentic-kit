/**
 * @file demo_support.h
 * @brief Shared plumbing for the business-service demos.
 *
 * Credentials come from the environment, exactly like the AI role demo: this
 * tool operates an already-activated device identity and never activates one.
 * ATOP signs and encrypts with devid + secret_key, so local_key is not read.
 */
#ifndef BIZ_SERVICES_DEMO_SUPPORT_H
#define BIZ_SERVICES_DEMO_SUPPORT_H

#include <stdbool.h>
#include <stdint.h>

#include "iot_client.h"

/**
 * @brief Initialize the SDK and open an IoT client from the environment.
 *
 * Reads TUYA_DEVICE_ID, TUYA_SECRET_KEY and TUYA_CA_FILE (all required) and
 * TUYA_REGION (optional, AY by default). MQTT is disabled and version reporting
 * is skipped, so the demo never touches the device's MQTT state or firmware
 * version record. Close with demo_client_close().
 *
 * @param[out] out Receives the client on OPRT_OK, NULL otherwise.
 * @return OPRT_OK, OPRT_INVALID_PARAMETER for a missing/invalid variable, or
 *         whatever iot_init_default()/iot_client_init() failed with.
 */
int demo_client_open(iot_client_t **out);

/** Release a client opened by demo_client_open(), including the CA buffer. */
void demo_client_close(iot_client_t *client);

/** Monotonic milliseconds from the client's PAL. Independent of UTC. */
int64_t demo_now_ms(const iot_client_t *client);

/** Print a call result: the rejection code/message when there is one. */
void demo_print_rejection(int rc, const iot_atop_rejection_t *rejection);

/** "2026-12-11 14:06:40" for a UTC epoch; "?" when out of range. */
void demo_format_utc(char *buf, size_t cap, int64_t epoch_seconds);

/** "+08:00" / "-05:00" for a seconds-east-of-UTC offset. */
void demo_format_offset(char *buf, size_t cap, int32_t offset_seconds);

/** "Fog" for 121; the numeric code when it is not in TUYA_WEATHER_CONDITION_*. */
const char *demo_condition_name(int32_t code);

/** Print the devid with its middle masked, so a log can be shared safely. */
void demo_print_masked_devid(const char *devid);

#endif /* BIZ_SERVICES_DEMO_SUPPORT_H */
