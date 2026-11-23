# DP layer never initiates uplink; the application drives reporting and the connection lifecycle

The IoT client does no background work: it never auto-reconnects MQTT, and the DP
layer never publishes on its own (no report-on-connect, and no cloud-query-triggered
report — there is no device-query protocol). The application owns the connect/reconnect
loop (`iot_client_connect()` and `iot_client_process()`) and initiates all DP reports.
After each successful connect or reconnect, the app calls `iot_dp_report_all()` to
refresh the cloud's cached DP state. It can queue subsequent changes with
`iot_dp_report()` or `iot_dp_report_all_dirty()`.

The app controls when it queues each report and when its MQTT owner thread sends it.
Other application threads may queue reports while the connection is established.
Restored values (`dp_state` / `iot_dp_restore_json`) seed the local cache. The next
application-initiated report refreshes the cloud and the phone app.

## Consequences

- `iot_client_process()` returns an error when it detects lost transport or a stalled
  QoS 1 publish. The app reconnects and queues a fresh report.
- The MQTT owner sends queued reports. When queueing or sending fails, or closure
  discards a queued report, the SDK restores the relevant dirty bits.
