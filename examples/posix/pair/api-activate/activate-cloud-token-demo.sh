#!/usr/bin/env bash
#
# activate-cloud-token-demo.sh
#
# End-to-end cloud Activation demo (Method 1: Provisioning Token).
# Assumes this script, tuya_openapi.py, and activate_demo binary are all
# in the same directory (produced by CMake build).
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

# -- Configuration (edit these or export before running) -----------------------

export TUYA_CLIENT_ID="${TUYA_CLIENT_ID:-your_client_id}"
export TUYA_CLIENT_SECRET="${TUYA_CLIENT_SECRET:-your_secret}"
export TUYA_BASE_URL="${TUYA_BASE_URL:-https://openapi.tuyacn.com}"

TIME_ZONE_ID="${TIME_ZONE_ID:-Asia/Shanghai}"

# Device credentials (passed to the C activate_demo binary)
UUID="${UUID:-uuid17a65d2314ac60f5}"
AUTHKEY="${AUTHKEY:-tNn74X0lff222ocdUVVFYmjP15oWr9Vn}"
PRODUCT_KEY="${PRODUCT_KEY:-5gkeobhit9sd6odu}"
FIRMWARE_KEY="${FIRMWARE_KEY:-}"

# -- Step 1: Get a Provisioning Token ------------------------------------------

echo "=== Step 1: Get a Provisioning Token ==="
TOKEN_RESP=$(python3 ./tuya_openapi.py open-sdk-token --time-zone-id "$TIME_ZONE_ID")
echo "$TOKEN_RESP"

TOKEN=$(echo "$TOKEN_RESP" | python3 -c "import sys,json; print(json.load(sys.stdin)['result']['token'])")
REGION=$(echo "$TOKEN_RESP" | python3 -c "import sys,json; print(json.load(sys.stdin)['result']['region'])")
SECRET=$(echo "$TOKEN_RESP" | python3 -c "import sys,json; print(json.load(sys.stdin)['result']['secret'])")
PAIRING_TOKEN="${REGION}${TOKEN}${SECRET}"
echo "Pairing token: $PAIRING_TOKEN"

# -- Step 2: Activate device with the Token ------------------------------------

echo ""
echo "=== Step 2: Activate device ==="
./activate_demo "$PAIRING_TOKEN" "$UUID" "$AUTHKEY" "$PRODUCT_KEY" "$FIRMWARE_KEY"
