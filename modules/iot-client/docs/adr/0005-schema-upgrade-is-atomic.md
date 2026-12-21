# Schema upgrade is atomic

The active schema and DP registry describe the same device state. Prepare the
candidate registry before changing either. Under the DP lock, copy compatible
values and their dirty flags, seed defaults, and then install both at once.
Enum labels keep their meaning when indices change. Compatible RAW values stay
in memory across the upgrade and remain excluded from persistence snapshots.

An unusable schema or preparation failure leaves the active schema, values, and
dirty flags intact. This includes allocation failures during value copying and
default initialization. Missing schemas during cloud Activation or regular
initialization can still use loose mode.

Notify the application after commit and outside the DP lock. The application
then saves the matching schema and DP snapshot and drives its own reporting.
