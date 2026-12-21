---
title: OpenSDK Device Cloud Activation
sidebar_label: OpenSDK Device Cloud Activation
---

# OpenSDK Device Cloud Activation

The POSIX `cloud_activation_demo` shows two flows. The developer can activate the device in the cloud and use the returned credentials to initialize it, or request a device Activation token and let the device complete Activation through ATOP. Run the example on a device or host that already has network access. If you already have an Activation JSON file, [load the credentials and connect to MQTT](#use-saved-credentials).

## Configure the cloud project {#cloud-project-setup}

1. Sign in to the [Tuya Developer Platform](https://platform.tuya.com/). Under **Cloud Development → Cloud Services → My Services**, select the data centre, find **Cloud Device Activation Service**, and open its resource subscription. [Cloud Device Activation Service details](https://platform.tuya.com/cloud/products/detail?abilityId=2130959549123797082)
2. In **Cloud Development → Project Management**, create or edit the cloud project. If the project's **Device Registration Method** offers cloud Activation, select it and save the project.
3. Confirm that the target project appears under **Authorized Projects** in the service details. You can also grant access from the project's **Service API** tab. [Grant API permissions to a cloud project](https://developer.tuya.com/cn/docs/iot/applying-for-api-group-permissions?id=Ka6vf012u6q76)
4. In the same authorized cloud project, go to **Overview → Authorization Key** and find the **Access ID (Client ID)** and **Access Secret (Client Secret)**. Take the factory UUID and Auth Key from the same row of the device authorization list and obtain the corresponding product PID. Use the OpenAPI hostname and device region for the same data centre. [Find your cloud project credentials](https://developer.tuya.com/cn/docs/iot/manage-projects?id=Ka49p0n8vkzm6) · [Get a device authorization code](../get-authkey.md)

## Build and configure the example {#build-the-example}

Run the following commands from the repository root. The C example and its Python script will be in `build-examples/`.

```sh
cmake -S examples/posix -B build-examples
cmake --build build-examples --target cloud_activation_demo
```

### Enter the Activation credentials {#openapi-credentials}

Run the commands below in a terminal on the developer host. Paste the value at each prompt and press Enter. The terminal displays the Access ID and shows one `*` for each character of the Access Secret and Auth Key.

| Prompt | Value | Environment variable for automation |
|---|---|---|
| `Cloud project Access ID` | Access ID of the authorized cloud project | `TUYA_CLIENT_ID` |
| `Cloud project Access Secret` | Access Secret of the same cloud project | `TUYA_CLIENT_SECRET` |
| `Device factory Auth Key` | Auth Key from the same row as the UUID in the device authorization list | `TUYA_DEVICE_AUTH_KEY` |

Python uses the cloud project credentials to obtain an OpenAPI `access_token`. The factory Auth Key signs the Activation request. Python uses it for direct Activation, and the C example uses it for device Activation.

The script defaults to `https://openapi.tuyacn.com` for the China data centre. For another data centre, pass `--base-url` and the OpenAPI endpoint before the subcommand, or set `TUYA_BASE_URL` for the Python process. Replace `DEVICE_UUID`, `PRODUCT_PID`, and `Asia/Shanghai` with the device UUID, product PID, and time zone ID for the device's location. Replace `SDK_FULL_VERSION` with the full SDK version used on the device, such as `agentic-kit_0.5.0-dev`. Run `tools/bump_version show` to check the version in the current checkout.

Replace `CA_PEM_PATH` with the path to a PEM CA file that can verify the Tuya TLS endpoints. The C example requires a readable CA file. [TLS Certificate Verification](../guides/tls-cert-verification.md)

## Option 1. Activate in the cloud {#direct-cloud-activation}

`cloud-activate` calls `POST /v2.0/cloud/thing/device/open-sdk/active`. It signs `uuid|time` with the factory Auth Key using HMAC-SHA256, sends the signature in uppercase hexadecimal, and uses Unix milliseconds for `time`. [Activate an OpenSDK device](https://developer.tuya.com/cn/docs/cloud/4db62e17a7?id=Kg6wiibrgkawz)

`--output` creates an owner-only credential file after successful Activation and prints its saved path. To reactivate a device that was previously activated but not reset, add `--device-id "the device ID from the previous Activation"`. Once the file is saved, [load the credentials and connect to MQTT](#use-saved-credentials).

```sh
python3 build-examples/tuya_openapi.py cloud-activate --uuid "DEVICE_UUID" --product-key "PRODUCT_PID" --sdk-full-ver "SDK_FULL_VERSION" --time-zone-id "Asia/Shanghai" --output build-examples/activation.json
```

## Option 2. Issue a token and activate on the device {#device-activation-with-token}

`activation-token` calls `POST /v2.0/cloud/thing/device/open-sdk/token` and prints `{region}{token}{secret}`, the format expected by the SDK. The token is valid for 300 seconds. [Get an OpenSDK device Activation token](https://developer.tuya.com/cn/docs/cloud/026dc1f98c?id=Kg6wii0ipiltz)

Run the entire command on one line. In an interactive terminal, Python prompts for any missing cloud project credentials first, and the C example prompts for the factory Auth Key after receiving the token. For automation, provide `TUYA_DEVICE_AUTH_KEY` to the C process. The device saves its credentials and schema before attempting to connect to MQTT, and prints the region for that file.

```sh
python3 build-examples/tuya_openapi.py activation-token --time-zone-id "Asia/Shanghai" | ./build-examples/cloud_activation_demo token "CA_PEM_PATH" "DEVICE_UUID" "PRODUCT_PID" build-examples/token-activation.json
```

## Load credentials and connect to MQTT {#use-saved-credentials}

The Activation JSON contains `device_id`, `sec_key`, and `local_key` under `result`, along with optional `schema_id` and `schema` fields. The `init` command loads these fields and connects to MQTT. Replace `AY` with the device's region code. If you activated with a token, use the code printed in `Saved Activation result for region …` and use `build-examples/token-activation.json` as the file path.

```sh
./build-examples/cloud_activation_demo init AY "CA_PEM_PATH" build-examples/activation.json
```

The example prints `MQTT connected for device …` after connecting and subscribing, then closes the connection and exits. If the first MQTT connection fails after the device saves the credentials, retry with `init` and the saved file. The example saves credentials under `build-examples/`, which Git ignores. Transfer credential files securely and move any files you need to keep to protected storage.

## Troubleshooting {#troubleshooting}

- **`Usage` followed by `BrokenPipeError`.** Check that the right side of the pipe includes `token <ca.pem> <uuid> <product_key> <new_activation.json>`. The C example exits early when operands are missing, closing the pipe before Python writes the token.
- **`No device Activation token received on standard input`.** Check the preceding Python output for the cloud error code, message, and request ID. When the cloud rejects the token request, the C example receives empty input.
- **Cloud error `2602` with `agentic-kit pairing app not found`.** Confirm the cloud project, data centre, and Cloud Device Activation Service authorization. Enable cloud Activation if the registration option is available. If the error persists, give Tuya support the request ID, cloud project, and data centre so they can confirm how to enable or link the pairing app used by this API. [Submit a technical ticket](https://developer.tuya.com/cn/docs/iot/troubleshooting?id=K9258orwg9heh)
- **`Activation output file already exists`.** Load the existing credentials with `init`, or specify a new output filename for the new credentials.
