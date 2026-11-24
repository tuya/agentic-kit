# MQTT AI control remains application-composed

The IoT Client consumes authenticated MQTT protocol-9000 AI control notices and
passes their event type and data to an application callback. It does not depend
on the RTC TCP Client, inject TAI Events, stop playback, or send an automatic
acknowledgement. One application thread owns the MQTT socket, sends queued
publishes, and processes incoming packets. Producer threads may queue messages
while connected. The application combines MQTT and RTC receive callbacks in
its own synchronized state.

We chose a separate MQTT control path because intentional RTC receive
backpressure stalls every Frame on that Connection, including a later ChatBreak.
Keeping the modules independent preserves their existing threading models and
lets an interrupt reach the application without waiting behind media bytes.

## Consequences

- The application must keep MQTT connected and call `iot_client_process()` while
  a TAI Session is active.
- Queue synchronization covers ownership transfer only. Packet ID allocation,
  full-frame writes, and PUBACK processing run on the connection owner thread.
- The owner closes the connection on transport loss or when a publish exceeds
  `AGENTIC_KIT_MQTT_PUBACK_LIVENESS_MS` (30 seconds by default) without a PUBACK.
  The application controls reconnection.
- Callback data is borrowed and the callback must return promptly.
- Event correlation, duplicate suppression, queue flushing, and rejection of
  stale media are application responsibilities.
- A server notice does not imply calling `tai_chat_break()` or ending a
  server-VAD uplink.
