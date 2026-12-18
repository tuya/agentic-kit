# Business service examples: weather and time reference

Reads cloud data through `biz-client`'s weather and time services. macOS/Linux,
no sound card, display or RTC library needed. Both programs make HTTPS requests
only: no MQTT connection is opened and the device's firmware version record is
never touched.

Credentials come from the environment; the programs never activate a device. The
device must already be activated in the cloud.

| Variable | Required | Meaning |
|---|---|---|
| `TUYA_DEVICE_ID` | yes | devid of an activated device |
| `TUYA_SECRET_KEY` | yes | device secret key, at least 16 bytes |
| `TUYA_CA_FILE` | yes | trusted CA for the device's region (PEM) |
| `TUYA_REGION` | no | `AY` `AZ` `UE` `EU` `WE` `IN` `SG`, defaults to `AY` |

**`local_key` is not needed.** An ATOP request body is signed and encrypted with
`devid` + `secret_key`; `local_key` is for LAN communication and neither
interface uses it.

Do not put secrets in source or on the command line. The credentials are what
the device printed when it activated—see `examples/posix/pair/api-activate/`.

## Building

The build generates mbedTLS's PSA crypto driver wrappers with Python, and those
scripts need `jsonschema` and `jinja2`. A bare `python3` often has neither — on
macOS `command -v python3` is usually a Homebrew or pyenv interpreter with
nothing installed. The root `CMakeLists.txt` checks for them at configure time
and stops with the interpreter path and the file to install from, so this fails
early rather than deep inside mbedTLS.

The simplest fix is a throwaway environment kept at the repository root:

```sh
python3 -m venv .venv
./.venv/bin/pip install -r requirements-build.txt
source .venv/bin/activate
```

Note that it has to be **activated**, not just put on `PATH`: `FindPython3`
honours `VIRTUAL_ENV`, and a `PATH` entry alone loses to the highest-versioned
interpreter on the machine.

Then build standalone from the SDK root, so the pairing demos' QR/imaging
dependencies are not pulled in:

```sh
cmake -S examples/posix/biz-services -B build-biz
cmake --build build-biz --target weather_demo time_demo -j 4
```

`Python3_EXECUTABLE` is cached in `CMakeCache.txt` at configure time. If a
previous configure picked the wrong interpreter, activating a different
environment does not replace it — delete the build directory, or pass
`-DPython3_EXECUTABLE=/path/to/python3`, and configure again.

## Weather

```sh
./build-biz/weather_demo          # current conditions + 3-day forecast
./build-biz/weather_demo 7        # current conditions + 7-day forecast
```

The output has two sections, matching the two mutually exclusive request modes:
current conditions omit `w.date.N`, the forecast adds it. Each call is one
complete signed HTTPS round trip, and the duration in the section header is that
round trip.

```
-- current conditions (w.* unsuffixed)—412 ms --
  location      Shanghai, Huangpu  310101
  temperature     18 °C
  uv index        0
  wind speed      not returned
```

**The `present` bitmap is the point.** `uvi`, `co`, `aqi` and temperatures can
legitimately be 0, so a value alone cannot distinguish "the cloud did not return
this" from "the cloud returned 0". Every line therefore prints either the value
or `not returned`; there is no "0, but meaning unknown" case. The `location`
fields are all strings and carry no bitmap: an absent field is the empty string,
printed as `(city not returned)`.

In current mode sunrise and sunset always come back in GMT (the header notes
`LOCAL` is only honoured in forecast mode), so that call asks for GMT explicitly
while the forecast asks for LOCAL.

## Time reference

```sh
./build-biz/time_demo
./build-biz/time_demo --set-clock
```

This service returns a **time reference**, not a live clock query: the cloud
gives the UTC instant of its answer plus the timezone/DST rule, and the device
derives the current instant from a monotonic clock. When the response carries a
rule it also carries an `ack_id`; the program acknowledges it right after
"persisting" the rule, which is what tells the cloud it can stop re-sending an
unchanged rule. The program calls the service twice on purpose, to demonstrate
the incremental contract.

```
-- sync pass 1—388 ms --
  server reference      2026-12-11 06:12:40 UTC  (1796971960)
  timezone in this resp yes
  std offset            -05:00 (-18000 s)
  DST windows           2
    [0] 2026-03-08 07:00:00 -> 2026-11-01 06:00:00 UTC
    [1] 2027-03-14 07:00:00 -> 2027-11-07 06:00:00 UTC

-- applying the reference --
  rule                  accepted from this response
  -> would persist: 2 DST window(s), base offset -18000 s
  reference             anchored to the monotonic clock

-- acknowledging --
  rule                  stored (in memory for this demo)
  ack                   sent for id 0-0; the cloud may now stop re-sending this rule

-- after the first sync --
  derived UTC now       2026-12-11 06:12:40 UTC  (1796971960)
  standard offset       -05:00
  daylight saving       not in effect
  effective offset      -05:00
  local now             2026-12-11 01:12:40
  device clock          2026-12-11 06:12:52 UTC  (1796971972)
  would correct by      -12 s
```

If the rule has not changed, the second call's response omits `config`:
`timezone in this resp` prints `no`, the program takes the keep-the-stored-rule
branch, and there is nothing to acknowledge:

```
  rule                  not sent; keeping the stored one

-- acknowledging --
  ack                   nothing new to acknowledge
```

**`timezone_present == false` is not an error.** This is the easiest part of the
interface to get wrong: a successful call with no rule means "unchanged, use what
you had", not "this device has no timezone". If the device has never received a
rule, the program says so explicitly and keeps UTC.

The program keeps a `clock_state_t`—the accepted rule, the reference point and
the monotonic millisecond it was sampled at—which is structurally what an
application persists. The example leaves it in memory and prints `would persist`
instead of writing a file or NVS.

### `--set-clock`

By default the program only prints how far and in which direction it would
correct the device clock. It **never changes the host clock**, and even with
`--set-clock` it only prints the `settimeofday()` arguments an application would
use, without executing them. The SDK never sets the device clock—`AGENTS.md`
puts UTC synchronisation on the application—and on Linux the call needs root
or `CAP_SYS_TIME`.

### One precondition

The request is signed with the platform UTC clock, so a device must already have
*some* starting point before the first sync—an RTC, SNTP, a build-time fallback
or the user. This service cannot be the first source of time. The SDK no longer
refuses the call when the clock is unset, so an absent clock shows up as a
server-side rejection or as a reference that is unusable for TLS, not as a local
`OPRT_UNINITIALIZED`.

## Latency

Each call prints one duration in its section header (`— N ms —`). That number
covers DNS, TCP, the TLS handshake and the cloud's processing—ATOP does not
reuse connections, so every call is an independent request. It is the cost a
product actually pays, but do not compare it with a desktop `curl` that reuses
a connection.

The program does not sample repeatedly or compute percentiles: two calls in one
process, and reporting a p95 from that would be self-deception. Wrap it in your
own loop if you need throughput numbers.

## See also

- API documentation: `modules/biz-client/include/tuya_weather.h`, `tuya_dynamic_config.h`
- Docs site: the Business Client reference and the ATOP generic-call guide
- Domain vocabulary: `modules/biz-client/CONTEXT.md`
