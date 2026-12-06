# Public API

The glossary defines the repository's [public API](../glossary/public-api.md)
and [ABI](../glossary/abi.md) boundaries.

The installed interface is the set of headers listed as public by
[`sdk_core/CMakeLists.txt`](../../sdk_core/CMakeLists.txt):

- [`livox_lidar_api.h`](../../include/livox_lidar_api.h) — lifecycle,
  callbacks, queries, control commands, logging, and upgrade entry points;
- [`livox_lidar_def.h`](../../include/livox_lidar_def.h) — public enums,
  structures, packets, callback types, and status values;
- [`livox_lidar_cfg.h`](../../include/livox_lidar_cfg.h) — platform event-backend
  selection used by the headers and implementation.

Declarations in `sdk_core/` and bundled dependency headers are implementation
details unless a separate compatibility record explicitly says otherwise.

## Lifecycle functions

The primary sequence is `LivoxLidarSdkInit`, callback registration,
`LivoxLidarSdkStart`, and `LivoxLidarSdkUninit`. `GetLivoxLidarSdkVer` reports
the compiled numeric SDK version. Initialization accepts a configuration path
and optional host and logger settings as declared in the checked-out header.

Registrations made through `SetLivoxLidarInfoCallback`,
`SetLivoxLidarInfoChangeCallback`, `SetLivoxLidarDeviceAdmissionCallback`, and
`LivoxLidarAddCmdObserver` are scoped to one initialized SDK lifecycle.
`LivoxLidarSdkUninit` removes those registrations and stops retaining their
`client_data` pointers; it does not own or free the application data. A later
successful `LivoxLidarSdkInit` does not restore the old registrations.
Applications that restart the SDK in one process must register each required
callback or observer again with currently valid `client_data` before calling
`LivoxLidarSdkStart`.

Serialize initialization and uninitialization on an application control thread,
and stop concurrent application API work before uninitialization. Do not call
`LivoxLidarSdkUninit` from an SDK callback: on an I/O thread it returns without
stopping the session, so the control thread must perform shutdown. Uninitialization
joins discovery, command, and data I/O work before clearing manager state, then
joins diagnostic writers and releases sockets and poll backends. Failed
initialization also releases partially created resources. Repeated
uninitialization is safe; a later initialization creates new I/O loops.

The SDK uses an existing `console` logger when an application has registered
one in the shared spdlog registry. Otherwise the SDK creates a private logger
with the configured console and rotating-file sinks. SDK shutdown and failed
initialization release the SDK's logging handle and preserve the application's
logger registrations and default logger.

## Asynchronous callbacks

The API exposes callbacks for point-cloud packets, IMU packets, device
information, command observation, state changes, query results, and command
completion. Callback parameters and structures are defined in
[`livox_lidar_def.h`](../../include/livox_lidar_def.h).

`SetLivoxLidarDeviceAdmissionCallback` is the fail-closed boundary for view and
type-wide discovery. Exact `lidar_ip` configurations are operator allowlists and
do not invoke it. Other protocol-valid responders remain unregistered and
cannot establish command, data, log, or debug routes unless the callback returns
`true`. Its source handle, device type, and serial are attacker-influenced
network values; applications should compare all applicable fields with trusted
inventory and must not treat the callback as transport authentication. An
approval is bound to that source address, device type, and serial for the SDK
session, so a later conflicting discovery is rejected.

Applications must establish their own synchronization and shutdown ordering.
Do not infer ownership or a lifetime beyond the declaration, implementation,
and focused tests for the exact revision.

Point-cloud and IMU callback/context pairs and point-cloud observer lists are
snapshotted together under a mutex for each admitted datagram. Application
callbacks run after that mutex is released and may replace registrations or
remove observers, including themselves. Replacement or removal does not wait
for a previously captured callback: keep its function and `client_data` alive
until those invocations finish, using application synchronization or completion
of `LivoxLidarSdkUninit` on the control thread. The SDK never frees `client_data`.
Point-cloud/IMU callbacks and point-cloud observers must also be registered again
after a new initialization.

Commands are registered for completion before transport sends them. A fast ACK
or local send failure can therefore invoke the callback before the initiating
API function returns. The first ACK, timeout, or send failure to remove the
pending command owns its completion; later events do not invoke it again. The
callback runs outside the pending-command lock and may submit another command.

Control ACKs are delivered only when the source handle and command ID match
the pending request and the payload contains a complete
`LivoxLidarAsyncControlResponse`. An incomplete or mismatched ACK leaves the
request pending for a valid response or its normal timeout.

## Control and query functions

Public functions cover device information queries, data format and scan
settings, network destinations, work modes, time synchronization, filtering,
field-of-view controls, debug recording, and firmware upgrade. Availability and
accepted values vary by device family and firmware. Official Livox protocol and
product documentation determines device semantics.

`SetLivoxLidarRmcSyncTime` interprets the date and time in a GPRMC sentence as
UTC. The SDK sends the whole-second timestamp as nanoseconds since the Unix
epoch, independent of the host time zone.

In the state JSON delivered to the callback registered with
`SetLivoxLidarInfoCallback`, `install_attitude.x_mm`, `install_attitude.y_mm`
and `install_attitude.z_mm` are signed 32-bit integers in millimetres.

During a firmware upgrade, the SDK reports a terminal result after the
corresponding progress callback returns. If an upgrade worker cannot start
or a command submission fails without delivering a callback, the device's
progress observer receives `kLivoxLidarEventErr`. A worker launch failure can
invoke that observer on the thread calling `UpgradeLivoxLidars`.

If every reboot command attempt times out, the upgrade reports
`kLivoxLidarEventTimeout` and fails. Successful completion still requires an
acknowledged reboot; exhausting retries is not treated as confirmation.

Each device upgrade also has a steady-clock deadline derived from the accepted
firmware size and the existing per-command retry budgets. Ten successful
busy-or-erasing start replies end that device's session with
`kLivoxLidarEventTimeout`; expiry of the overall deadline produces the same
result at the next state transition before another command is submitted.
Progress polling starts a
five-minute steady-clock stall allowance, renewed only when the reported
percentage exceeds its previous maximum. Unchanged or decreasing replies
time out when that allowance expires; rapid replies do not consume it by count.
Increasing progress and the ordinary successful transfer and acknowledged
reboot sequence continue normally.

`SetLivoxLidarUpgradeFirmwarePath` accepts a package only when its CRC-valid
header declares a nonempty payload no larger than 128 MiB and the file contains
exactly that payload followed by one firmware tail. Truncated packages and
packages with trailing bytes are rejected, and rejection clears any previously
loaded package data.

The applied 1.5.2 source adds Mid-360L point-cloud frequency and time-filter
controls and extends IMU-range control to Mid-360L. The prior
`SetLivoxLidarPpsSyncMode` symbol and enum remain available for consumers of
this downstream. Both it and the new `SetLivoxLidarTimeFilterMode` send key
`0x0026` with the same one-byte values; use official device documentation to
interpret the command on each device and firmware version.

`QueryLivoxLidarInternalInfo` omits optional IMU-range (`0x002B`) from the
default MID-360S query. A reported same-device comparison on firmware
`35.1.1.11` found that this key caused the entire read to return `0x20`.
Consumers must allow the optional field to be absent from that query. Explicit
`SetLivoxLidarImuRange` operations, parsing of received IMU-range values, and
other device-family query lists remain available and unchanged. This does not
mean all MID-360S firmware lacks IMU-range support.

For an information-query ACK, callback status `kLivoxLidarStatusSuccess` means
that a response was delivered: applications must also check `response->ret_code`
before using its values. Device error `0x20` is preserved. The public broad
query does not automatically retry a rejected or timed-out request. After
admission, view-mode discovery can issue another read on a later discovery
response until setup succeeds; that retry behavior is unchanged. See the
[MID-360S hardware procedure](mid360s-information-query.md) for qualification
of an exact candidate revision.

## Compatibility discipline

A public-header change can affect source compatibility, ABI, callback lifetime,
or wire behavior even when it appears small. Such a change requires its own
issue, compatibility analysis, focused verification, updated documentation,
and review in the same pull request. This guide is an index; the headers remain
the exact revision-specific declaration source.

`DirectLidarStateInfo` appends the two new query fields after the existing
`imu_range` member. Existing member offsets are retained, while its packed size
grows from 464 to 466 bytes. Consumers that allocate, copy, or exchange this
structure by size must rebuild and assess their ABI boundary.

## Linking

The build produces `livox_lidar_sdk_static` and `livox_lidar_sdk_shared`.
Consumers should include only public headers and link one library form. Mixing
headers and libraries from different commits is outside the documented
compatibility boundary.
