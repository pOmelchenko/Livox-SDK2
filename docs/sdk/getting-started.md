# Getting started

This guide builds the maintained downstream and runs its smallest data sample.
Use an isolated, reviewed network setup and a configuration appropriate for the
connected device.

## 1. Select an immutable revision

Clone the downstream repository and check out the exact commit or downstream
release tag selected by your qualification process:

```sh
git clone https://github.com/pOmelchenko/Livox-SDK2.git
cd Livox-SDK2
git checkout <qualified-commit-or-tag>
```

Do not treat a mutable branch name as a release identity. Compare the selected
revision with [`DOWNSTREAM_REVISION.json`](../../DOWNSTREAM_REVISION.json) and
any applicable release record.

## 2. Build

The SDK and samples require CMake 3.10 or newer and a C++11 compiler.
Start in the repository root with a fresh build directory.

With CMake 3.13 or newer, use `-S` and `-B` to select the source and build
directories.

```sh
cmake -S . -B build
cmake --build build --parallel
```

With CMake 3.10 through 3.12, configure from inside the build directory.

```sh
mkdir build
(cd build && cmake ..)
cmake --build build
```

Both command sequences build the SDK libraries and samples. To install the
SDK, run the optional install target from the repository root.

```sh
cmake --build build --target install
```

Installation permissions and prefix are controlled by the local CMake setup.
Inspect the generated install plan before using elevated privileges.

## 3. Choose a sample configuration

Device-specific examples live beside each sample. For example:

- [`mid360_config.json`](../../samples/livox_lidar_quick_start/mid360_config.json)
- [`mid360s_config.json`](../../samples/livox_lidar_quick_start/mid360s_config.json)
- [`hap_config.json`](../../samples/livox_lidar_quick_start/hap_config.json)
- [`avia2_config.json`](../../samples/livox_lidar_quick_start/avia2_config.json)

Copy an example outside the source tree, review every address and port, and
adapt it to the isolated device network. Add the intended device addresses as
exact `lidar_ip` entries whenever possible. If the application intentionally
uses a type-wide configuration, it must register
`SetLivoxLidarDeviceAdmissionCallback` and approve only identities matched to a
trusted inventory; view mode has the same requirement. The
[configuration guide](configuration.md) explains the fields.

## 4. Run the quick-start sample

On a single-configuration build, the usual path is:

```sh
./build/samples/livox_lidar_quick_start/livox_lidar_quick_start \
  /path/to/reviewed-config.json
```

Multi-configuration generators place the executable in the selected
configuration subdirectory. The program should initialize the SDK, register
callbacks, start discovery, and print received device or data information.

## 5. Integrate the public interface

Use the installed headers or the repository's [`include/`](../../include/)
directory and link one SDK library. Follow the lifecycle in the
[SDK overview](overview.md). Start from a sample that exercises the required
feature, but keep sample code outside the public compatibility contract.

## 6. Shut down safely

Stop application API work, call `LivoxLidarSdkUninit` on a control thread outside
SDK callbacks, and release callback-owned state after that call returns. Keep
previous callback contexts alive when replacing or removing registrations:
those operations do not wait for already captured invocations. Device, network,
callback-lifetime, and concurrency
claims require focused verification on the exact revision and environment.

To restart the SDK in the same process, treat the next initialization as a new
lifecycle. After `LivoxLidarSdkInit` succeeds, register the required device
information, point-cloud and IMU callbacks and observers again with live
`client_data`, then
call `LivoxLidarSdkStart`. Registrations from the previous lifecycle are not
restored by initialization.

## Troubleshooting boundary

Build failures should include the commit SHA, platform, architecture, compiler,
CMake generator, and exact command. Runtime reports should remove credentials,
private network details, and raw captures before they are attached to an issue.
