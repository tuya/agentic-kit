#ifndef BLE_ONLY_DEMO_H
#define BLE_ONLY_DEMO_H

/**
 * @file ble_only_demo.h
 * @brief BLE-only (single-mode) provisioning demo: App-assisted activation.
 *
 * The device in this flow has no WiFi radio at all -- it is a BLE single-point
 * product. The phone App activates the device on the Tuya cloud out of band
 * and sends the Activation credentials over BLE in the extended Pairing
 * request (0x0001). The SDK validates the credentials, queues an ACK and
 * installs the bound form. Local DP control then runs over KEY_15.
 *
 * This demo plays both sides in one process to make the whole flow runnable
 * on a POSIX host:
 *  - the "cloud leg" performs the App-side activation (it reuses
 *    iot_client_init_on_boarding_with_token with the device's uuid/authkey,
 *    which is the same cloud registration the App triggers; a real device
 *    never makes this call itself);
 *  - the "BLE leg" drives the tuya-ble state machine over an in-process
 *    loopback: device-info handshake, extended Pairing, then a reconnect
 *    with bound device-info, Pairing and a DP write.
 *
 * @param token       Pairing token from Tuya OpenAPI, or NULL for the offline
 *                    dry run (a synthetic payload is used and the cloud leg
 *                    is skipped).
 * @param uuid        Device UUID (16 bytes, or 20 alphanumeric bytes).
 * @param authkey     Device auth key (32 bytes).
 * @param product_key Product key (8 to 16 bytes).
 * @return 0 on success, non-zero on error.
 */
int demo_ble_only_run(const char *token,
                      const char *uuid, const char *authkey,
                      const char *product_key);

#endif /* BLE_ONLY_DEMO_H */
