# SDK regression suite

The `tests/` directory is the standalone entrypoint for deterministic,
SDK-owned regressions. It builds only repository sources and public fixtures;
it does not download dependencies, require credentials, contact devices, or
infer platform and physical qualification from a unit-test result.

The common entrypoint requires CMake and CTest 3.20 or newer. Configure,
build, list, and run the Release suite from a clean checkout with:

```sh
cmake -S tests -B build/sdk-regressions -DCMAKE_BUILD_TYPE=Release
cmake --build build/sdk-regressions --config Release --parallel
ctest --test-dir build/sdk-regressions -C Release --show-only
ctest --test-dir build/sdk-regressions -C Release --output-on-failure
```

The common entrypoint adopts the focused callback-lifecycle, upgrade-lifecycle,
command-lifecycle, command-dispatch, command-channel, configuration, view-mode,
data-handler, discovery-response, GPRMC-validation, logger-path,
logger-payload, SDK-protocol, state-info, and FastCRC regressions. Their
standalone entrypoints remain available for focused platform work.

The macOS job also builds the [standalone SDK](../docs/sdk/getting-started.md#2-build)
from the repository root. This checks both libraries and all sample executables
with the compiler flags users get by default. AppleClang reports warnings
without promoting them to errors. The job builds the samples without running them.

## Callback lifecycle regressions

`callback_lifecycle/` exercises the public initialization/uninitialization facade
with production I/O threads, platform poll backends, timers, data callbacks,
and diagnostic managers. Only socket allocation and outbound sends are replaced:
allocated sockets are idle loopback sockets on ephemeral ports, and sends never
reach a network or device. Barriers hold an admitted callback while shutdown
waits, then verify that old I/O owners and sockets are released. It covers
unstarted/repeated stop, partial initialization, retry/reinitialization,
callback-thread shutdown rejection, concurrent callback/context replacement,
self-removing observers, and debug capture toggling alongside logger access.

Configure the focused root with `-DCALLBACK_LIFECYCLE_ENABLE_ASAN=ON` for
ASan/UBSan or `-DCALLBACK_LIFECYCLE_ENABLE_TSAN=ON` for ThreadSanitizer; use
separate build directories. The packed-C++ configuration alignment limitation
is excluded only in ASan/UBSan builds, as in `view_mode/`. These host checks do
not qualify physical-device shutdown, firmware logging, or consumer adoption.

## Upgrade lifecycle regressions

`upgrade_lifecycle/` compiles the production upgrader and firmware parser with
command submission replaced by a deterministic callback queue. It drives the
complete upgrade acknowledgement sequence, overlaps the final two progress observers, and checks
that completion remains unpublished until the terminal observer returns. It
also covers worker launch failure and both forms of send failure (with an
inline retry callback and without a callback), plus exhausted reboot timeouts
as a terminal failure. It then destroys the upgrader while retaining a terminal callback and
checks that late delivery is detached from the released object. No network or
device is contacted. Injected steady-clock cases cover repeated busy/erase
responses, rapid unchanged progress, the elapsed-time stall boundary, strict
progress advances and regressions, and the overall session deadline. They also
verify successful completion after repeated progress replies and preserve the
reboot-timeout failure checks. Firmware parser cases require an exact header, nonempty
payload, and tail layout; reject payloads above 128 MiB, truncation, and trailing
bytes; and check that a rejected replacement cannot expose a prior payload.

For GCC or Clang, configure this focused entrypoint with
`-DUPGRADE_LIFECYCLE_ENABLE_SANITIZERS=ON` to enable ASan/UBSan. The check does
not qualify physical-device timing or firmware compatibility.

## Command dispatch regressions

`command_dispatch/` compiles the real general and device-family command
handlers, packet codec, request builders, and state parser. Test doubles replace
only transport and unrelated managers. It checks control ACK boundaries in both
receive paths, request matching, recovery after an incomplete response, and the
real Mid-360L setup callback. Controlled receiver/timer threads also exercise
ACKs arriving before send returns, send errors, timeout races, logger sends,
null callbacks, and callback reentry across HAP, Mid-360, Mid-360S, Mid-360L,
and Avia2. It does not contact physical devices.

For GCC or Clang, configure this focused entrypoint with
`-DCOMMAND_DISPATCH_ENABLE_SANITIZERS=ON` to enable ASan/UBSan. Alignment
instrumentation is excluded because of the inherited packed C++ configuration
layout; the remaining checks, including vptr instrumentation, stay enabled.

## Command channel regressions

`command_channel/` compiles the production device manager with recording socket
and event-loop doubles. It checks multicast status subscriptions for the
Mid-360 family and Avia2 in both SDK roles, unchanged unicast command routing,
subscription deduplication, distinct groups and interfaces, error propagation,
and cleanup. The production network helper is also compiled on each platform.
The default command-channel suite performs no network I/O.

On Unix, `-DCOMMAND_CHANNEL_ENABLE_LOOPBACK_TEST=ON` adds a focused test using
the production socket helper. It sends unicast and multicast status-sized
messages over loopback at an ephemeral port with multicast TTL zero, and checks
failed membership handling. This optional check depends on host networking
support and does not qualify firmware or physical devices.

## Network interface regressions

`network/` compiles the production Unix socket helper. Deterministic syscall
doubles exercise its Apple branch on Unix and its Linux branch on native Linux.
They check exact local-address matching across mixed interface entries,
wildcard and broadcast behavior, retained bind, reuse, and multicast settings,
and enumeration and socket-option failures. The Apple branch also checks index
lookup failures. Both check list cleanup and socket closure, including
descriptor zero. The Apple tests on Linux exercise source-level behavior.

On macOS and native Linux, the common suite additionally runs
`livox_network_native_tests` with real sockets. It reads the effective
`IP_BOUND_IF` or `SO_BINDTODEVICE`, checks shared-port and broadcast behavior,
and delivers unicast and multicast packets over loopback at ephemeral ports
with multicast TTL zero. The Linux environment must allow `SO_BINDTODEVICE`
on a fresh UDP socket. Only the inherited 200 MiB
`SO_RCVBUF` request is capped to 64 KiB by the test adapter to avoid dependence
on host buffer limits; all other socket operations reach the kernel. Production
buffer sizing is unchanged. Physical routing with overlapping Wi-Fi and
Ethernet subnets requires separate device verification. See the
[macOS device procedure](../docs/sdk/macos-network-interface.md).

Configure the focused suite with `cmake -S tests/network -B build/network`.
Windows continues to compile its unchanged helper in `command_channel/` and
does not compile the Unix interface tests.

## Configuration regressions

`configuration/` reads a public JSON fixture through the production parser and
checks fixed-port normalization for both default and explicit Mid-360L device
configurations. It covers all five device ports, unchanged host settings,
already-canonical values, individual zero ports, and the existing Mid-360,
Mid-360S, HAP, and Avia2 behavior. The fixture uses documentation-only addresses;
the tests do not open sockets or qualify physical-device behavior.

## View-mode regressions

`view_mode/` exercises the production public initialization/uninitialization
facade, JSON parser, device manager, general and model-specific command handlers,
packet codec, and request builders. A synthetic discovery/ACK exchange verifies
firmware-type queries, ordinary information reads, data-channel creation,
configuration commands, and the public device-information callback. Discovery
fixtures also assert default denial, explicit application rejection and
approval, source/advertised-address agreement, and session identity binding.
It covers fresh and repeated view sessions, JSON master/non-master roles,
transitions to view mode, independent framework configurations, and retry after
logger or I/O-initialization failure.

The #54 regressions call the public information-query API and inspect encoded
packets for all five supported query lists. MID-360S excludes optional IMU-range;
the other lists, including MID-360L's IMU-range key, retain their wire fixtures.
A synthetic MID-360S rejects queries containing `0x002B` and otherwise completes
view discovery. Both receive paths preserve successful query data and device
error `0x20`; duplicate/late ACKs, send failure, timeout and repeated timer ticks
check single completion without query-level retries. The explicit IMU-range
setter and state parser are also exercised. These fixtures do not establish
firmware support; use the separate
[MID-360S hardware procedure](../docs/sdk/mid360s-information-query.md).

Recording socket and I/O-loop doubles prevent network access and asynchronous
event-loop work. A test-only translation unit redirects the production device
manager's final `sendto` call, including its real discovery-sender thread, to
the recording transport. No private-access macros or friend peers are used.
These checks do not establish real I/O shutdown/quiescence (#56), physical
device compatibility, or Android qualification.

With GCC or Clang, configure `tests/view_mode` with
`-DVIEW_MODE_ENABLE_SANITIZERS=ON` for focused ASan/UBSan. The inherited
packed-C++ configuration alignment limitation is excluded, as in
`command_dispatch/`; other undefined-behavior and address checks stay enabled.
The suite is also included in the common platform matrix and a Linux sanitizer
job.

`livox_discovery_concurrency_tests` injects discovery UDP replies through the
production device manager while its real discovery-sender thread broadcasts.
It covers view and exact-IP sessions, validates outgoing packet checksums, and
checks that error-status replies do not create command side effects. Socket
receive fixtures are thread-local to avoid adding synchronization between the
production send and receive codecs. Configure a separate focused build with
`-DVIEW_MODE_ENABLE_TSAN=ON` and run this case under ThreadSanitizer to detect
shared mutable CRC state. ASan/UBSan and TSan cannot be combined in one build.

## GPRMC parser regressions

`gprmc/` tests both the field validator and `ParseGPRMC` from the production
`command_impl.cpp`. Parser cases cover complete timestamps, fractional-time
compatibility, a leap day, missing fields, and empty or short time/date fields.
CTest fixes `TZ=UTC0` for deterministic timestamp expectations; this does not
change or qualify production timezone semantics. Test-only stubs abort if the
parser reaches unrelated command, configuration, or transport dependencies.

Run the focused memory-safety checks with a Clang or GCC-compatible compiler:

```sh
cmake -S tests/gprmc -B build/gprmc-sanitizers \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGPRMC_ENABLE_SANITIZERS=ON
cmake --build build/gprmc-sanitizers --config RelWithDebInfo --parallel
ctest --test-dir build/gprmc-sanitizers -C RelWithDebInfo --output-on-failure
```

These tests check parser bounds and existing timestamp conversion. They do not
exercise command delivery, physical-device synchronization, checksum checking,
or full validation of calendar/time input.

## API inventory

`cmake/LivoxSdkApiInventory.cmake` is the test-owned, machine-readable API map.
It distinguishes three kinds of surface:

- the installed compatibility contract in `include/livox_lidar_api.h`,
  `include/livox_lidar_def.h`, and `include/livox_lidar_cfg.h`;
- current internal module seams in `sdk_core`, grouped by owning module without
  promoting their headers to installed API;
- the narrow FastCRC wire contract consumed by the SDK, separate from generic
  vendored RapidJSON and spdlog implementation.

Configuration compares the inventory with all public function declarations in
the selected `livox_lidar_api.h`. An added, removed, or renamed installed
entrypoint therefore requires an explicit inventory decision. The current
inventory contains 65 functions. The state-info regression target also checks
the retained offsets of the pre-sync packed public structure. Public types,
callbacks, enum values, and layout contracts remain authoritative in the three
installed headers; this focused check does not establish a general ABI guarantee.

## Selecting an SDK source tree

By default the tests compile production files from the checkout that owns this
`tests/` directory. `LIVOX_SDK_SOURCE_DIR` selects another Livox-SDK2 source
tree while leaving the test tree unchanged:

```sh
cmake -S tests -B build/sdk-regressions-upstream \
  -DCMAKE_BUILD_TYPE=Release \
  -DLIVOX_SDK_SOURCE_DIR=/absolute/path/to/Livox-SDK2
```

The selected directory must contain `include`, `sdk_core`, `3rdparty`, and the
three installed public headers. Focused entrypoints accept the same option:

```sh
cmake -S tests/fastcrc -B build/fastcrc-upstream \
  -DCMAKE_BUILD_TYPE=Release \
  -DLIVOX_SDK_SOURCE_DIR=/absolute/path/to/Livox-SDK2
```

Use an absolute path so common and focused entrypoints resolve the same source
tree.

## Contract and downstream regression subsets

`LIVOX_SDK_TEST_SUITE` selects `all` (the default), `contract`, or
`downstream_regression`. The current portable contract subset contains the
FastCRC wire tests. The remaining targets protect downstream fixes and may
either fail behaviorally or fail to compile against the pinned upstream base
until later issues remove their downstream implementation coupling.

To build and run only the portable subset against a clean pinned-upstream
worktree:

```sh
cmake -S tests -B build/sdk-contract-upstream \
  -DCMAKE_BUILD_TYPE=Release \
  -DLIVOX_SDK_SOURCE_DIR=/absolute/path/to/pinned-upstream \
  -DLIVOX_SDK_TEST_SUITE=contract
cmake --build build/sdk-contract-upstream --config Release --parallel
ctest --test-dir build/sdk-contract-upstream -C Release --output-on-failure
```

Upstream comparison records one result per target: `PASS` when the contract is
shared, `BEHAVIORAL_FAIL` when a downstream regression exposes a behavior
delta, or `COMPILE_FAIL` when the test depends on downstream implementation.
Do not patch the upstream source tree to obtain a green comparison.

The source-root harness was checked on 2026-08-17 against pinned upstream
`08f523c930b2f0ba1e98a6afaa8d7476bf479908`:

| Target | Result | Current evidence |
|---|---|---|
| `livox_fastcrc_tests` (Release) | `PASS` | Builds and passes as the portable contract subset |
| `livox_fastcrc_tests` (ASan/UBSan) | `BEHAVIORAL_FAIL` | Pinned upstream reaches an alignment sanitizer failure; downstream passes |
| `livox_sdk_protocol_tests` | `BEHAVIORAL_FAIL` | Three declared-length regressions differ |
| `livox_state_info_tests` | `BEHAVIORAL_FAIL` | Six state-info regressions differ |
| `livox_data_handler_tests` | `BEHAVIORAL_FAIL` | 100 data-boundary assertions differ |
| `livox_logger_payload_tests` | `BEHAVIORAL_FAIL` | Logger initialization and six payload boundaries differ |
| `livox_logger_path_tests` | `COMPILE_FAIL` | Requires downstream `directory_creation_plan.h` |
| `livox_command_observer_admission_tests` | `COMPILE_FAIL` | Requires a downstream admission helper |
| `livox_detection_data_tests` | `COMPILE_FAIL` | Requires a downstream admission helper |
| `livox_command_lifecycle_tests` | `COMPILE_FAIL` | Uses downstream private test seams and callback state |

This table is comparison evidence for the pinned revision, not a requirement
that later upstream revisions preserve the same failures.
