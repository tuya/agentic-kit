#!/usr/bin/env python3
"""
Tuya OpenAPI (Highway) CLI for user sync, provisioning, and OpenSDK Activation.

Environment variables:
    TUYA_CLIENT_ID      - Highway client ID
    TUYA_CLIENT_SECRET  - Highway client secret
    TUYA_BASE_URL       - API base URL (e.g. https://openapi.tuyacn.com)
    TUYA_SCHEMA         - App schema (default for sync-user)
    TUYA_DEVICE_AUTH_KEY - factory Auth Key for cloud-activate
"""

import argparse
import getpass
import hashlib
import hmac
import json
import os
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import warnings


def hmac_sha256(key, message):
    return hmac.new(key.encode("utf-8"), message.encode("utf-8"), hashlib.sha256).hexdigest().upper()


class TuyaOpenAPIClient:

    def __init__(self, client_id, secret, base_url):
        self.client_id = client_id
        self.secret = secret
        self.base_url = base_url.rstrip("/")
        self.access_token = None

    def _sha256(self, data):
        return hashlib.sha256((data or "").encode("utf-8")).hexdigest()

    def _calc_sign(self, access_token, timestamp, method, path, body):
        content_sha256 = self._sha256(body)
        headers_str = ""
        str_to_sign = f"{method.upper()}\n{content_sha256}\n{headers_str}\n{path}"
        sign_src = f"{self.client_id}{access_token or ''}{timestamp}{str_to_sign}"
        return hmac_sha256(self.secret, sign_src)

    def _http_request(self, method, url, headers, body=None):
        data = body.encode("utf-8") if body else None
        req = urllib.request.Request(url, data=data, headers=headers, method=method.upper())
        try:
            with urllib.request.urlopen(req, timeout=30) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            return json.loads(e.read().decode("utf-8"))

    def get_token(self):
        path = "/v1.0/token?grant_type=1"
        timestamp = str(int(time.time() * 1000))
        sign = self._calc_sign("", timestamp, "GET", path, None)
        headers = {
            "client_id": self.client_id,
            "t": timestamp,
            "sign_method": "HMAC-SHA256",
            "sign": sign,
        }
        resp = self._http_request("GET", self.base_url + path, headers)
        if resp.get("success"):
            self.access_token = resp["result"]["access_token"]
            return self.access_token
        else:
            print(f"Error getting token: {json.dumps(resp, indent=2)}", file=sys.stderr)
            sys.exit(1)

    def request(self, method, path, body=None, params=None):
        if not self.access_token:
            self.get_token()

        body_str = json.dumps(body) if body else None

        if params and method.upper() == "GET":
            qs = urllib.parse.urlencode(sorted(params.items()))
            sign_path = f"{path}?{qs}"
            url = f"{self.base_url}{path}?{qs}"
        else:
            sign_path = path
            url = self.base_url + path

        timestamp = str(int(time.time() * 1000))
        sign = self._calc_sign(self.access_token, timestamp, method, sign_path, body_str)
        headers = {
            "client_id": self.client_id,
            "access_token": self.access_token,
            "t": timestamp,
            "sign_method": "HMAC-SHA256",
            "sign": sign,
            "Content-Type": "application/json",
        }
        resp = self._http_request(method, url, headers, body_str)

        if resp.get("code") == 1010:
            self.get_token()
            timestamp = str(int(time.time() * 1000))
            sign = self._calc_sign(self.access_token, timestamp, method, sign_path, body_str)
            headers.update({
                "access_token": self.access_token,
                "t": timestamp,
                "sign": sign,
            })
            resp = self._http_request(method, url, headers, body_str)

        return resp


def cmd_sync_user(client, args):
    schema = args.schema or os.environ.get("TUYA_SCHEMA")
    if not schema:
        print("Error: --schema or TUYA_SCHEMA env var is required", file=sys.stderr)
        sys.exit(1)

    password_md5 = hashlib.md5(args.password.encode("utf-8")).hexdigest()

    body = {
        "country_code": args.country_code,
        "username": args.username,
        "password": password_md5,
        "username_type": args.username_type,
    }
    if args.nick_name:
        body["nick_name"] = args.nick_name
    if args.time_zone_id:
        body["time_zone_id"] = args.time_zone_id

    path = f"/v1.0/apps/{schema}/user"
    resp = client.request("POST", path, body=body)
    print(json.dumps(resp, indent=2, ensure_ascii=False))


def cmd_pairing_token(client, args):
    body = {
        "uid": args.uid,
        "paring_type": args.paring_type,
        "time_zone_id": args.time_zone_id,
    }
    if args.home_id:
        body["home_id"] = args.home_id
    if args.uuid:
        body["extension"] = {"uuid": args.uuid}

    resp = client.request("POST", "/v1.0/device/paring/token", body=body)
    print(json.dumps(resp, indent=2, ensure_ascii=False))


def cmd_pairing_result(client, args):
    path = f"/v1.0/device/paring/tokens/{args.token}"

    if args.poll:
        timeout = args.timeout
        interval = 1
        elapsed = 0
        while elapsed < timeout:
            resp = client.request("GET", path)
            result = resp.get("result", {})
            success_list = result.get("success", [])
            if success_list:
                print(json.dumps(resp, indent=2, ensure_ascii=False))
                return
            elapsed += interval
            if elapsed < timeout:
                print(f"Polling... {elapsed}s / {timeout}s", file=sys.stderr)
                time.sleep(interval)
        print(f"Timeout after {timeout}s, last response:", file=sys.stderr)
        print(json.dumps(resp, indent=2, ensure_ascii=False))
    else:
        resp = client.request("GET", path)
        print(json.dumps(resp, indent=2, ensure_ascii=False))


def activation_result(response):
    if not isinstance(response, dict):
        raise ValueError("OpenSDK response is not an object")
    if response.get("success") is not True:
        code = response.get("code", "unknown")
        message = response.get("msg")
        request_id = response.get("tid")
        detail = f"OpenSDK request failed (code {code})"
        if isinstance(message, str) and message:
            detail += f": {json.dumps(message, ensure_ascii=False)}"
        if isinstance(request_id, str) and request_id:
            detail += f" (request ID {json.dumps(request_id)})"
        raise ValueError(detail)
    result = response.get("result")
    if not isinstance(result, dict):
        raise ValueError("OpenSDK response is missing its result object")
    return result


def request_cloud_activation(client, args):
    timestamp = time.time_ns() // 1_000_000
    body = {
        "uuid": args.uuid,
        "time_zone_id": args.time_zone_id,
        "product_key": args.product_key,
        "sdk_full_ver": args.sdk_full_ver,
        "time": timestamp,
        "sign": hmac_sha256(args.authkey, f"{args.uuid}|{timestamp}"),
    }
    for name in ("soft_ver", "device_id", "ip"):
        value = getattr(args, name)
        if value is not None:
            body[name] = value

    response = client.request("POST", "/v2.0/cloud/thing/device/open-sdk/active", body=body)
    result = activation_result(response)
    for key in ("device_id", "sec_key", "local_key"):
        if not isinstance(result.get(key), str) or not result[key]:
            raise ValueError(f"OpenSDK response is missing {key}")
    return response


def cmd_cloud_activate(client, args):
    if args.output is None:
        print(json.dumps(request_cloud_activation(client, args), ensure_ascii=False))
        return

    path = os.path.abspath(args.output)
    if os.path.lexists(path):
        raise FileExistsError(f"Activation output file already exists: {path}")

    temporary = tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", prefix=".activation-",
                                            dir=os.path.dirname(path), delete=False)
    try:
        with temporary:
            response = request_cloud_activation(client, args)
            json.dump(response, temporary, ensure_ascii=False)
            temporary.write("\n")
            temporary.flush()
            os.fsync(temporary.fileno())
        # Publish the complete private file without replacing a concurrent writer's result.
        os.link(temporary.name, path)
    finally:
        os.unlink(temporary.name)


def cmd_activation_token(client, args):
    body = {"uuid": args.uuid, "time_zone_id": args.time_zone_id}
    response = client.request("POST", "/v2.0/cloud/thing/device/open-sdk/token", body=body)
    result = activation_result(response)
    region, token, secret = (result.get(key) for key in ("region", "token", "secret"))
    if (region not in ("AY", "AZ", "UE", "EU", "WE", "IN", "SG")
            or not isinstance(token, str) or not 1 <= len(token) <= 63
            or not token.isascii() or not token.isprintable() or any(c in token for c in '\\"')
            or not isinstance(secret, str) or not secret.isascii() or len(secret) != 4
            or not secret.isprintable()):
        raise ValueError("OpenSDK response contains an invalid region, token, or secret")
    print(f"{region}{token}{secret}")


def prompt_masked_secret(prompt):
    if sys.version_info >= (3, 14):
        return getpass.getpass(prompt, echo_char="*")
    if os.name != "posix":
        return getpass.getpass(prompt)

    import termios
    import tty

    fd = sys.stdin.fileno()
    try:
        original_mode = termios.tcgetattr(fd)
    except termios.error:
        return getpass.getpass(prompt)

    characters = []
    try:
        tty.setcbreak(fd)
        print(prompt, end="", file=sys.stderr, flush=True)
        while True:
            character = sys.stdin.read(1)
            if character in ("\n", "\r"):
                return "".join(characters)
            if character in ("", "\x04"):
                raise EOFError
            if character in ("\b", "\x7f"):
                if characters:
                    characters.pop()
                    print("\b \b", end="", file=sys.stderr, flush=True)
            elif character.isprintable():
                characters.append(character)
                print("*", end="", file=sys.stderr, flush=True)
    finally:
        termios.tcsetattr(fd, termios.TCSAFLUSH, original_mode)
        print(file=sys.stderr, flush=True)


def prompt_activation_credentials(args):
    try:
        if not args.client_id:
            print("Cloud project Access ID: ", end="", file=sys.stderr, flush=True)
            args.client_id = input()
        with warnings.catch_warnings():
            warnings.simplefilter("error", getpass.GetPassWarning)
            if not args.secret:
                args.secret = prompt_masked_secret("Cloud project Access Secret: ")
            if args.command == "cloud-activate" and not args.authkey:
                args.authkey = prompt_masked_secret("Device factory Auth Key: ")
    except getpass.GetPassWarning:
        sys.exit("Error: cannot hide credential input. Set the credential environment variables.")
    except (EOFError, KeyboardInterrupt):
        sys.exit("\nCredential input cancelled")


def main():
    parser = argparse.ArgumentParser(
        description="Tuya OpenAPI CLI for user sync, provisioning, and OpenSDK Activation"
    )
    parser.add_argument("--client-id", default=os.environ.get("TUYA_CLIENT_ID"),
                        help="Cloud project Access ID (env: TUYA_CLIENT_ID)")
    parser.add_argument("--secret", default=os.environ.get("TUYA_CLIENT_SECRET"),
                        help="Cloud project Access Secret (env: TUYA_CLIENT_SECRET)")
    parser.add_argument("--base-url", default=os.environ.get("TUYA_BASE_URL", "https://openapi.tuyacn.com"),
                        help="API base URL (env: TUYA_BASE_URL)")

    sub = parser.add_subparsers(dest="command", required=True)

    # sync-user
    p_sync = sub.add_parser("sync-user", help="Create or update a user")
    p_sync.add_argument("--schema", default=None,
                        help="App schema identifier (env: TUYA_SCHEMA)")
    p_sync.add_argument("--country-code", required=True, help="Country code, e.g. 86")
    p_sync.add_argument("--username", required=True, help="Username (phone/email/other)")
    p_sync.add_argument("--password", required=True, help="Raw password (will be MD5 hashed)")
    p_sync.add_argument("--username-type", type=int, default=3,
                        choices=[1, 2, 3], help="1=phone, 2=email, 3=other (default: 3)")
    p_sync.add_argument("--nick-name", default=None, help="Nickname")
    p_sync.add_argument("--time-zone-id", default=None, help="Timezone, e.g. Asia/Shanghai")

    # pairing-token
    p_pair = sub.add_parser("pairing-token", help="Generate a device pairing token")
    p_pair.add_argument("--uid", required=True, help="Tuya user ID")
    p_pair.add_argument("--paring-type", required=True, choices=["BLE", "AP", "EZ"],
                        help="Pairing type")
    p_pair.add_argument("--time-zone-id", required=True, help="Timezone, e.g. Asia/Shanghai")
    p_pair.add_argument("--home-id", default=None, help="Home ID (optional)")
    p_pair.add_argument("--uuid", default=None, help="Device UUID (required for BLE)")

    # pairing-result
    p_result = sub.add_parser("pairing-result", help="Query pairing result by token")
    p_result.add_argument("--token", required=True, help="Pairing token")
    p_result.add_argument("--poll", action="store_true",
                          help="Poll until devices found or timeout")
    p_result.add_argument("--timeout", type=int, default=100,
                          help="Poll timeout in seconds (default: 100)")

    p_activate = sub.add_parser("cloud-activate", help="Activate an OpenSDK device on the cloud")
    p_activate.add_argument("--uuid", required=True)
    p_activate.add_argument("--time-zone-id", required=True)
    p_activate.add_argument("--product-key", required=True)
    p_activate.add_argument("--sdk-full-ver", required=True)
    p_activate.add_argument("--authkey", default=os.environ.get("TUYA_DEVICE_AUTH_KEY"),
                            help="Factory Auth Key (env: TUYA_DEVICE_AUTH_KEY)")
    p_activate.add_argument("--soft-ver", help="Device firmware version")
    p_activate.add_argument("--device-id", help="Device ID from a previous Activation")
    p_activate.add_argument("--ip", help="Device IP address")
    p_activate.add_argument("--output", help="Save the result to a new private JSON file")

    p_token = sub.add_parser("activation-token", help="Issue an OpenSDK Activation token for the device")
    p_token.add_argument("--uuid", required=True)
    p_token.add_argument("--time-zone-id", required=True)

    args = parser.parse_args()

    if args.command in ("cloud-activate", "activation-token") and sys.stdin.isatty():
        prompt_activation_credentials(args)

    if not args.client_id or not args.secret:
        print("Error: --client-id/--secret or TUYA_CLIENT_ID/TUYA_CLIENT_SECRET env vars required",
              file=sys.stderr)
        sys.exit(1)

    client = TuyaOpenAPIClient(args.client_id, args.secret, args.base_url)

    if args.command == "sync-user":
        cmd_sync_user(client, args)
    elif args.command == "pairing-token":
        cmd_pairing_token(client, args)
    elif args.command == "pairing-result":
        cmd_pairing_result(client, args)
    else:
        try:
            if args.command == "cloud-activate":
                if not args.authkey:
                    parser.error("cloud-activate requires --authkey or TUYA_DEVICE_AUTH_KEY")
                cmd_cloud_activate(client, args)
            else:
                cmd_activation_token(client, args)
        except (ValueError, OSError) as exc:
            print(f"Error: {exc}", file=sys.stderr)
            sys.exit(1)


if __name__ == "__main__":
    main()
