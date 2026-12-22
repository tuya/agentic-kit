---
title: OpenSDK 签名算法示例
sidebar_label: OpenSDK 签名算法
sidebar_position: 2.5
---

# OpenSDK 签名算法示例

[云端直接激活](../tutorials/openapi-activate-new.md#方式二云端直接激活)接口 `POST /v2.0/cloud/thing/device/open-sdk/active` 中的 `sign` 参数按以下方式计算：

- 签名参数格式：`uuid|time`（`time` 为 13 位毫秒时间戳，⚠️注意：取当前时间戳，5分钟内有效）
- 密钥：设备的 `authKey`
- 算法：HMAC-SHA256，结果转为大写

下面提供 Python、Java、Go、Node.js 四种语言的计算示例。以 `uuid="tuya_demo_uuid"`、`authKey="tuya_demo_authkey"`、`time="1796811635182"` 为例，四个示例的输出均为：

```
78823DBD97EC7AE6A55BB253831BFBA405F00B746DA9E843B77D2C4EEC4F4CC4
```

## Python {#python}

```python
import hmac
import hashlib

uuid = "tuya_demo_uuid"
auth_key = "tuya_demo_authkey"
time = "1796811635182"  # 13 位毫秒时间戳，实际调用时取当前时间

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
        String time = "1796811635182"; // 13 位毫秒时间戳，实际调用时取当前时间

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
	time := "1796811635182" // 13 位毫秒时间戳，实际调用时取当前时间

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
const time = "1796811635182"; // 13 位毫秒时间戳，实际调用时取当前时间

const sign = crypto
  .createHmac("sha256", authKey)
  .update(`${uuid}|${time}`)
  .digest("hex")
  .toUpperCase();

console.log(sign);
```
