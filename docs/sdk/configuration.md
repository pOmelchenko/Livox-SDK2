# Configuration

`LivoxLidarSdkInit` reads a JSON configuration file describing device families,
host interfaces, ports, optional multicast behavior, and logger settings.
Repository examples are starting points, not safe defaults for every network.

## Canonical examples

Each sample directory contains device-family configurations. The broadest set
is under [`samples/livox_lidar_quick_start/`](../../samples/livox_lidar_quick_start/).
Use the example matching the device family and the checked-out revision. The
Mid-360L configuration uses the `Mid360l` object and is illustrated by
[`mid360l_config.json`](../../samples/livox_lidar_quick_start/mid360l_config.json).

## Device and host network blocks

A device-family object such as `HAP` or `MID360` contains:

- `lidar_net_info`: device-side command, status, point, IMU, and log ports;
- `host_net_info`: a list of host interfaces and the device addresses assigned
  to each host;
- `lidar_ip`: device addresses expected on that host interface. Exact entries
  are the preferred admission allowlist;
- `host_ip`: the local interface address;
- `multicast_ip`: an optional multicast group for the host entry;
- `cmd_data_port`, `push_msg_port`, `point_data_port`, `imu_data_port`, and
  `log_data_port`: channel-specific ports.

Names and accepted shapes are implemented in
[`sdk_core/parse_cfg_file.cpp`](../../sdk_core/parse_cfg_file.cpp). Review that
source and the matching sample before relying on an optional field.

An exact `lidar_ip` entry admits only discovery and traffic whose UDP source
matches that configured address and whose discovered device type matches the
configuration. Omitting `lidar_ip` selects type-wide discovery, but a matching
packet is not admitted automatically. The application must register
`SetLivoxLidarDeviceAdmissionCallback` and return `true` only after matching the
source address, device type, and serial number to operator-controlled inventory.
Those callback values originate on the network and are not cryptographic proof
of device identity. Without the callback, type-wide discoveries are ignored
before device registration, command routing, or diagnostic-data handling.

During initialization, `ParamsCheck` normalizes device-side ports for `MID360`,
`Mid360s`, and `Mid360l` to command `56100`, status `56200`, point-cloud `56300`,
IMU `56400`, and log `56500`. Each noncanonical value is logged and replaced,
for both family defaults and configurations with explicit `lidar_ip` entries.
Host-side ports remain configurable. These are the fixed ports used by the
checked-out SDK handlers; normalization keeps receive routing consistent with
the device configuration requests.

For `MID360`, `Mid360s`, `Mid360l`, and `Avia2`, a configured multicast group
also receives status messages at `push_msg_port`. The SDK joins that group on
`host_ip` using a separate socket on the command event loop, for both controlling
and receiving instances. Unicast command routing and status reception remain
available. Subscription errors fail channel creation instead of silently
leaving an unusable receiver. Network and firewall settings must permit the
group on the selected interface.

On native Linux and macOS, the SDK scopes sockets created with an explicit
local IPv4 address to the interface that owns that address. Linux uses
`SO_BINDTODEVICE` and macOS uses `IP_BOUND_IF`. Set `host_ip` to the local
Ethernet address when that interface is wired to the LiDAR. This selects the
interface for discovery, control, and data sockets created with that address,
including multicast receivers. The operating system still manages routes for
other traffic, including management over Wi-Fi.

Socket creation fails if the address has no local interface or the kernel
rejects scoping. On Linux, older kernels or sandboxes that restrict
`SO_BINDTODEVICE` can therefore reject an explicit address. Empty and wildcard
addresses and the SDK's limited-broadcast receive sockets remain unscoped.
Interface selection runs at socket creation. Reinitialize the SDK after changing
the selected address or interface. Android continues to use the network selected
by the application or operating system. See the
[macOS network interface procedure](macos-network-interface.md) for the
Wi-Fi/Ethernet setup and verification limits on macOS.

## SDK role

Calling `LivoxLidarSdkInit(nullptr, host_ip, log_cfg_info)` initializes view
mode without a JSON file. Supply the local IPv4 address in `host_ip`; logger
configuration is optional. Each view-mode initialization creates a fresh
framework configuration with `master_sdk = true` before starting handlers or
I/O. View mode controls discovered devices, including querying their firmware
type and configuring data delivery after the application admission callback
approves them. Register that callback after every initialization and before
starting discovery-dependent application work. View mode does not inherit the
role or an earlier session's approvals. After uninitialization or a failed
startup, the next view-mode initialization selects this controlling role again.

JSON initialization preserves an explicitly configured `master_sdk` value,
including `false`. Use JSON configuration when a receiving instance is needed.

`master_sdk` controls the role in a multicast arrangement. The controlling
instance sends control commands and receives device data; receiving instances
are intended to receive point-cloud data without controlling the device. A
deployment must not configure more than one controlling instance for the same
device arrangement.

## Logger settings

- `lidar_log_enable` enables or disables receipt of device log data.
- `lidar_log_cache_size_MB` limits the configured log cache size in megabytes.
- `lidar_log_path` selects the storage directory.

Device log admission accepts only the defined real-time and exception types.
Per-device and process-wide queue and rate budgets apply before payloads are
copied, while the configured cache is enforced with byte and file-count
budgets. Cache cleanup reclaims completed files and does not unlink active
files.

Debug point-cloud recording uses bounded per-device and process-wide admission,
a 4 GiB process-wide byte budget, and a process-wide file-count ceiling.
Reaching a budget or a writer error stops the affected handler from accepting
more data; disabling capture releases unwritten reservations, while bytes
already written remain charged.

Log data can be sensitive and can consume substantial storage. Use an explicit
directory with suitable access controls and retention. On POSIX systems,
SDK-created diagnostic directories use mode `0700` and diagnostic files use
mode `0600`; the writer rejects symbolic-link path components and refuses
non-regular, differently owned, or multiply linked file targets. Existing
single-link regular files owned by the SDK process remain appendable but are
tightened to `0600`. Configure a real directory owned by the SDK process;
on macOS, use the real `/private/...` path for temporary directories exposed
through the `/var` symbolic link. Ancestor traversal needs search permission,
not permission to list each ancestor, on Linux and macOS. Arrange any
intentionally wider sharing outside the writer. Do not commit generated logs
or local paths.

## Review checklist

Before connecting a configuration to a device:

1. prefer exact `lidar_ip` entries and verify each address against trusted
   inventory;
2. check for port conflicts on the host;
3. confirm the device-family block matches the hardware and firmware guidance;
4. ensure only the intended instance can send control commands;
5. require an admission callback for intentional type-wide or view discovery;
6. choose a bounded log directory and retention policy;
7. remove credentials and private network details before sharing the file.

Configuration and firmware compatibility are device claims. Validate them on
the exact revision and environment; a successful build alone is insufficient.
