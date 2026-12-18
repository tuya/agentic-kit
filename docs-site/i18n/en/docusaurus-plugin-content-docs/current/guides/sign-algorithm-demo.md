---
title: OpenSDK Signature Algorithm Examples
sidebar_label: OpenSDK Signature Algorithm
sidebar_position: 2.5
---

# OpenSDK Signature Algorithm Examples

The `sign` parameter of the [Direct Cloud Activation](../tutorials/openapi-activate-new.md#方式二云端直接激活) endpoint `POST /v2.0/cloud/thing/device/open-sdk/active` is computed as follows:

- Signature parameter format: `uuid|time` (`time` is a 13-digit millisecond timestamp; ⚠️ Note: use the current timestamp — it is valid for 5 minutes)
- Key: the device's `authKey`
- Algorithm: HMAC-SHA256, with the result in uppercase

Below are examples in Python, Java, Go, and Node.js. With `uuid="tuya_demo_uuid"`, `authKey="tuya_demo_authkey"`, and `time="1796811635182"`, all four examples print:

```
78823DBD97EC7AE6A55BB253831BFBA405F00B746DA9E843B77D2C4EEC4F4CC4
```

## Python {#python}

```python
import hmac
import hashlib

uuid = "tuya_demo_uuid"
auth_key = "tuya_demo_authkey"
time = "1796811635182"  # 13-digit millisecond timestamp; use the current time in real calls

sign = hmac.new(
    auth_key.encode("utf-8"),
    f"{uuid}|{time}".encode("utf-8"),
    hashlib.sha256,
).hexdigest().upper()

print(sign)
```

## Java {#java}

```java
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;
import java.nio.charset.StandardCharsets;

public class SignDemo {
    public static void main(String[] args) throws Exception {
        String uuid = "tuya_demo_uuid";
        String authKey = "tuya_demo_authkey";
        String time = "1796811635182"; // 13-digit millisecond timestamp; use the current time in real calls

        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(authKey.getBytes(StandardCharsets.UTF_8), "HmacSHA256"));
        byte[] digest = mac.doFinal((uuid + "|" + time).getBytes(StandardCharsets.UTF_8));

        StringBuilder sign = new StringBuilder();
        for (byte b : digest) {
            sign.append(String.format("%02X", b));
        }
        System.out.println(sign);
    }
}
```

## Go {#go}

```go
package main

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"strings"
)

func main() {
	uuid := "tuya_demo_uuid"
	authKey := "tuya_demo_authkey"
	time := "1796811635182" // 13-digit millisecond timestamp; use the current time in real calls

	mac := hmac.New(sha256.New, []byte(authKey))
	mac.Write([]byte(uuid + "|" + time))
	sign := strings.ToUpper(hex.EncodeToString(mac.Sum(nil)))

	fmt.Println(sign)
}
```

## Node.js {#nodejs}

```javascript
const crypto = require("crypto");

const uuid = "tuya_demo_uuid";
const authKey = "tuya_demo_authkey";
const time = "1796811635182"; // 13-digit millisecond timestamp; use the current time in real calls

const sign = crypto
  .createHmac("sha256", authKey)
  .update(`${uuid}|${time}`)
  .digest("hex")
  .toUpperCase();

console.log(sign);
```
