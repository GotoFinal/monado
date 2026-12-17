Disclaimer: This fork is part of my Linux/VR setup to make it usable compared to my old Windows setup. Most fixes are designed to only work for me and my setup and to integrate with my other forks. Use at your own risk and expect it to not work for your needs. A lot of code is AI slop mess. My goal is to clean it up, commit by commit, and push upstream so that hopefully one day I don't need to have half of KDE and the VR stack forked just to make the system usable.  
My setup: Fedora, KDE, Nvidia. VR: BSB2. Mostly default setups.  
You can find full details on my current VR setup here: https://github.com/GotoFinal/linux-vr-setup

Many changes here expect you to use my WayVR fork that allows to control these settings.

## List of changes

### From Eidenz's fork (https://github.com/Eidenz/Monado)

- **Hotplug controllers and trackers.** Idk how you people can play vr without that. 
- **Freeze one client's controllers.** Holds the controller poses one app sees, while overlays and other apps keep tracking them. `monado-ctl --freeze <id>` / `--unfreeze <id>`, libmonado 1.9.
- **Tracking state, hold or release dark devices.** Reports whether a device is powered on and tracked, so a UI can grey out dead devices. A controller or tracker that powers off or loses tracking either holds its last pose (default) or is reported untracked like upstream. `XRT_HOLD_POSE_WHEN_OFF`.
- **Report where a device is.** `mnd_root_get_device_pose` gives a device's pose without an OpenXR session, so tools can measure where the headset is, for example to write a room setup without SteamVR.
- **Follow SteamVR's room setup while running.** The room setup (`chaperone_info.vrchap`, `lighthousedb.json`) was read once at startup. It is now checked every second, so a floor calibration done while Monado runs applies at once.

### Recovering from USB and display dropouts

- **Get the headset back after its USB drops.** The Lighthouse driver never reopens a USB device after an error, so any usb issue left head tracking dead until the service was restarted. The driver is now reloaded while keeping all devices and running apps; the headset is also reloaded if it stays stuck in "calibrating" for 10 s. `LH_HMD_RECOVERY=0` turns it off, `LH_HMD_STUCK_RELOAD_S` sets the stuck timeout. 
- **Reload the driver when receiver dongles come back.** When a USB hub with tracker dongles reset, every tracker on it was gone until a restart while Monado still listed them. The dongles on USB are now compared with the ones the driver opened, and the driver is reloaded when one comes back or a new one is plugged in. `LH_DONGLE_RECOVERY=0` turns it off.
- **Get the display back after it drops.** When the headset's display link went away (bad cable, or the cable pulled at the PC end) the service froze in the GPU driver and then ignored SIGTERM. The loss is now detected, the display released and taken again when it is back, keeping the service, sessions and devices. 
- **Lease the headset from the Wayland compositor, not through Xwayland.** Stopping the service crashed Xwayland a few seconds later, taking every X11 app with it: Xwayland closes the DRM lease's file descriptor twice. On KWin the lease now comes from the compositor directly (`wp_drm_lease_v1`), and display loss is handled there too. `XRT_COMPOSITOR_FORCE_NVIDIA=1` goes back to the old way.

### Runtime controls (libmonado and monado-ctl)

- **Render scale and frame rate cap at runtime**. Changes the resolution apps render at and how many display refreshes they skip, while the game runs, for all apps or one. The render scale works like SteamVR one. A frame divisor of N makes the app render every Nth refresh with the compositor reprojecting in between. `monado-ctl --set-scale`, `--set-fps-divisor` startup defaults `XRT_COMPOSITOR_APP_VIEW_SCALE_PERCENT`, `U_PACING_APP_FRAME_DIVISOR`.
- **Switch the display refresh rate at runtime.** The headset's refresh rate could only be picked at startup. It can now be changed while apps run, with or without an OpenXR session, and apps get the refresh rate changed event. `monado-ctl --list-refresh-rates`, `--set-refresh-rate <hz>`, `XRT_COMPOSITOR_DESIRED_REFRESH_RATE` at startup.
- **Display colour gain**. A per-channel multiplier applied in the lens pass, for a warmer image at night like OyasumiVR's colour temperature on Windows. `monado-ctl --color-gain R,G,B`, `--color-temp <kelvin>`, `XRT_COMPOSITOR_COLOR_GAIN`.
- **Dynamic resolution**. Moves the render scale to keep a target frame rate: down when the app misses its frame rate due to GPU load, up when the GPU has room. Should not affect the scale when CPU limited. Needs NVIDIA's NVML for the GPU load. `monado-ctl --dynamic-resolution=on,target=...,min=...,max=...`.
- **Turn a controller or tracker off**. Like SteamVR's "Turn off controller", for example to save a nearly empty battery while sleeping in VR. `monado-ctl --power-off <id>`. 
- **Turn controllers and trackers off on exit.** Like SteamVR does by default. `IPC_POWER_OFF_ON_EXIT=0` keeps them on.
- **Override a device's pose for apps**. Another program can give apps a path of poses for a device instead of its tracked pose. Only apps see it, overlays keep the real pose. I use it for my NemuriXR integration.  
- **IO modes per kind of input, per caller**. An overlay can set, per app, what happens to its poses, hand tracking, buttons, triggers, thumbsticks and haptics: pass, zero, or hold the last value. My WayVR fork uses it so the game doesn't drop what you are holding while you use a menu etc.
- **Keep runtime settings over a restart.** What monado-ctl or libmonado set for the whole service (render scale, frame divisor, supersample filter, colour gain, hold-pose-when-off, refresh rate, dynamic resolution) was lost on every restart. It is now saved in `runtime_settings.conf` in the config directory and applied at startup, before environment variables.

### Image quality

- **Supersample filter in the lens pass**. Above 100 % render scale the app's image was read with one sample per pixel, which skips texels and shimmers. It is now averaged over 2x2 to 4x4 samples depending on how many texels each pixel covers. Also, as soon as any overlay was shown, the app's image was first squashed into an image of the recommended size, so everything rendered above 100 % was lost and the image was resampled twice. With quad, cylinder or equirect overlays on top, the lens pass now reads the app's image directly and blends the overlays in. Also fixes old frames showing at the edge of the view when xrizer renders into a corner of a larger swapchain. `XRT_COMPOSITOR_SUPERSAMPLE_FILTER`, `monado-ctl --supersample-filter`.
- **Optional margin around the field of view.** At low frame rates the timewarp turns the image for head movement, and the edge of the view showed black. `LH_FOV_MARGIN_DEG` makes apps render a few degrees more on every side (2 degrees on a Beyond is about 15 % more pixels). Off by default. The log now also shows how the panel fits into the driver's field of view. Might be removed later, I don't think I use it anymore.

### Screenshots and mirror

- **In-headset screenshots on trigger + system button**, like SteamVR. Saves the left eye's view as PNG to `~/Pictures/Monado` (`MONADO_SCREENSHOT_DIR`), with the black border cropped and a shutter sound. `LH_SCREENSHOT_CHORD=0` turns it off.
- **Pick the eyes and crop the black in the debug window's mirror.** Envision starts Monado with the debug window, which shows the left eye. More like SteamVR view mirror. Can be also turned off easily.

### Stability and smaller fixes

- **Refuse a broken playspace offset.** A NaN stage offset from WayVR's free rotation made every app's view NaN; Monado then refused each frame and xrizer took VRChat down. Non-finite offsets are now refused.
- **Race in the IPC server.** monado-ctl and libmonado use a client's app systems and compositor under the global lock, but the client's own thread added and destroyed them without it, so a client exiting while being controlled could be used after free.
- **Shared memory leak in the IPC client.** Every libmonado connect/disconnect leaked a file descriptor and a mapping; a tool polling the service ran out of fds after about half an hour.
- **Faster shutdown.** On shutdown the service waited 3 s for every client to leave, including libmonado clients that are never asked to. Envision sends SIGKILL 2 s after SIGTERM, so the service was killed before it released the devices and the display. It now waits only for the apps it asked to exit, up to 1 s (`IPC_SHUTDOWN_CLIENT_WAIT_MS`).
- **Frame pacing with a frame divisor.** With immediate frame returns enabled, an app on a frame divisor was woken too early and sampled its poses up to a whole app period early.
- **Sleep before waiting for the present.** NVIDIA's present wait polls in ~20 µs sleeps on the realtime compositor thread until the image is shown. The thread now sleeps until 1 ms before the planned present first. `XRT_COMPOSITOR_PRESENT_WAIT_LEAD_MS`. (to be tested more)

### Logging

- **Service log on disk.** Envision only shows the service's output in its own window, so after a crash or a tracking problem there was nothing left to read. Every log line is also written to `$XDG_STATE_HOME/monado/monado-service.log` (previous run in `.1`), with a backtrace on a crash. `MONADO_SERVICE_LOG_COPY=0` turns it off.
- **Lighthouse driver log in that file.** The driver's own log lines are the only record of base stations, tracking resets and device loss. They are now kept by default, written from a separate thread with a rate limit. `LH_DRIVER_LOG=0` turns it off.
- **Frame timing log.** Refreshes that went by without a new image weren't logged at all. They are now logged with where the time went, plus a summary every 60 s per app.

---

# Monado - XR Runtime (XRT)

<!--
Copyright 2018-2021, Collabora, Ltd.

SPDX-License-Identifier: CC-BY-4.0

This must stay in sync with the last section!
-->

> * Main homepage and documentation: <https://monado.freedesktop.org/>
> * Promotional homepage: <https://monado.dev>
> * Maintained at <https://gitlab.freedesktop.org/monado/monado>
> * Latest API documentation: <https://monado.pages.freedesktop.org/monado>
> * Continuously-updated changelog of the default branch:
>   <https://monado.pages.freedesktop.org/monado/_c_h_a_n_g_e_l_o_g.html>

Monado is an open source XR runtime delivering immersive experiences such as VR
and AR on mobile, PC/desktop, and any other device
(because gosh darn people
come up with a lot of weird hardware).
Monado aims to be a complete and conforming implementation
of the OpenXR API made by Khronos.
The project is primarily developed on GNU/Linux, but also runs on Android and Windows.
"Monado" has no specific meaning and is just a name.

## Monado source tree

* `src/xrt/include` - headers that define the internal interfaces of Monado.
* `src/xrt/compositor` - code for doing distortion and driving the display hardware of a device.
* `src/xrt/auxiliary` - utilities and other larger components.
* `src/xrt/drivers` - hardware drivers.
* `src/xrt/state_trackers/oxr` - OpenXR API implementation.
* `src/xrt/targets` - glue code and build logic to produce final binaries.
* `src/external` - a small collection of external code and headers.

## Getting Started

Dependencies include:

* [CMake][] 3.13 or newer (Note Ubuntu 18.04 only has 3.10)
* Python 3.6 or newer
* Vulkan headers and loader - Fedora package `vulkan-loader-devel`
* OpenGL headers
* Eigen3 - Debian/Ubuntu package `libeigen3-dev`
* glslangValidator - Debian/Ubuntu package `glslang-tools`, Fedora package `glslang`.
* libusb
* libudev - Debian/Ubuntu package `libudev-dev`, Fedora package `systemd-devel`
* Video 4 Linux - Debian/Ubuntu package `libv4l-dev`.

Optional (but recommended) dependencies:

* libxcb and xcb-xrandr development packages
* [OpenHMD][] 0.3.0 or newer (found using pkg-config)

Truly optional dependencies, useful for some drivers, app support, etc.:

* Doxygen - Debian/Ubuntu package `doxygen` and `graphviz`
* Wayland development packages
* Xlib development packages
* libhidapi - Debian/Ubuntu package `libhidapi-dev`
* OpenCV
* libuvc - Debian/Ubuntu package `libuvc-dev`
* libjpeg
* libbluetooth - Debian/Ubuntu package `libbluetooth-dev`
* libsdl - Debian/Ubuntu package `libsdl2-dev`

Experimental Windows support requires the Vulkan SDK and also needs or works
best with the following vcpkg packages installed:

* pthreads eigen3 libusb hidapi zlib doxygen

If you have a recent [vcpkg](https://vcpkg.io) installed and use the appropriate
CMake toolchain file, the vcpkg manifest in the Monado repository will instruct
vcpkg to locally install the dependencies automatically. The Vulkan SDK
installer should set the `VULKAN_SDK` Windows environment variable to point
at the installation location (for example, `C:/VulkanSDK/1.3.250.1`), though
make sure you open a new terminal (or open the CMake GUI) *after* doing that
install to make sure it is available.

Monado has been tested on these distributions, but is expected to work on almost
any modern distribution.

* Ubuntu 24.04, 22.04, 20.04, (18.04 may not be fully supported)
* Debian 11 `bookworm`, 10 `buster`
  * Up-to-date package lists can be found in our CI config file,
    `.gitlab-ci.yml`
* Archlinux

These distributions include recent-enough versions of all the
software to use direct mode,
without using any external, third-party, or backported
package sources.

See also [Status of DRM Leases][drm-lease]
for more details on specific packages, versions, and commits.

Due to the lack of a OpenGL extension: GL_EXT_memory_object_fd on Intel's
OpenGL driver, only the AMD
radeonsi driver and the proprietary NVIDIA driver will work for OpenGL OpenXR
clients. This is due to a requirement of the Compositor. Support status of the
extension can be found on the [mesamatrix website][mesamatrix-ext].

### CMake

Build process is similar to other CMake builds,
so something like the following will build it.

Go into the source directory, create a build directory,
and change into it.

```bash
mkdir build
cd build
```

Then, invoke [CMake to generate a project][cmake-generate].
Feel free to change the build type or generator ("Ninja" is fast and parallel) as you see fit.

```bash
cmake .. -DCMAKE_BUILD_TYPE=Debug -G "Unix Makefiles"
```

If you plan to install the runtime,
append something like `-DCMAKE_INSTALL_PREFIX=~/.local`
to specify the root of the install directory.
(The default install prefix is `/usr/local`.)

To build, [the generic CMake build commands][cmake-build] below will work on all systems,
though you can manually invoke your build tool (`make`, `ninja`, etc.) if you prefer.
The first command builds the runtime and docs,
and the second, which is optional, installs the runtime under `${CMAKE_INSTALL_PREFIX}`.

```bash
cmake --build .
cmake --build . --target install
```

Alternately, if using Make, the following will build the runtime and docs, then install.
Replace `make` with `ninja` if you used the Ninja generator.

```bash
make
make install
```

Documentation can be browsed by opening `doc/html/index.html` in the build directory in a web browser.

## Getting started using OpenXR with Monado

This implements the [OpenXR][] API,
so to do anything with it, you'll need an application
that uses OpenXR, along with the OpenXR loader.
The OpenXR loader is a glue library that connects OpenXR applications to OpenXR runtimes such as Monado
It determines which runtime to use by looking for the config file `active_runtime.json` (either a symlink to
or a copy of a runtime manifest) in the usual XDG config paths
and processes environment variables such as `XR_RUNTIME_JSON=/usr/share/openxr/0/openxr_monado.json`.
It can also insert OpenXR API Layers without the application or the runtime having to do it.

You can use the `hello_xr` sample provided with the OpenXR SDK.

The OpenXR loader can be pointed to a runtime json file in a nonstandard location with the environment variable `XR_RUNTIME_JSON`. Example:

```bash
XR_RUNTIME_JSON=~/monado/build/openxr_monado-dev.json ./openxr-example
```

For ease of development Monado creates a runtime manifest file in its build directory using an absolute path to the
Monado runtime in the build directory called `openxr_monado-dev.json`. Pointing `XR_RUNTIME_JSON` to this
file allows using Monado after building, without installing.

Note that the loader can always find and load the runtime
if the path to the runtime library given in the json manifest is an absolute path,
but if a relative path like `libopenxr_monado.so.0` is given,
then `LD_LIBRARY_PATH` must include the directory that contains `libopenxr_monado.so.0`.
The absolute path in `openxr_monado-dev.json` takes care of this for you.

Distribution packages for monado may provide the  "active runtime" file `/etc/xdg/openxr/1/active_runtime.json`.
In this case the loader will automatically use Monado when starting an OpenXR application. This global configuration
can be overridden on a per user basis by creating `~/.config/openxr/1/active_runtime.json`.

## Direct mode

On AMD and Intel GPUs our direct mode code requires a connected HMD to have
the `non-desktop` xrandr property set to 1.
Only the most common HMDs have the needed quirks added to the linux kernel.

If you know that your HMD lacks the quirk you can run this command **before** or
after connecting the HMD and it will have it. Where `HDMI-A-0` is the xrandr
output name where you plug the HMD in.

```bash
xrandr --output HDMI-A-0 --prop --set non-desktop 1
```

You can verify that it stuck with the command.

```bash
xrandr --prop
```

## Running Vulkan Validation

To run Monado with Vulkan validation the loader's layer functionality can be used.
```
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ./build/src/xrt/targets/service/monado-service
```
The same can be done when launching a Vulkan client.

If you want a backtrace to be produced at validation errors, create a `vk_layer_settings.txt`
file with the following content:
```
khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG,VK_DBG_LAYER_ACTION_BREAK
khronos_validation.report_flags = error,warn
khronos_validation.log_filename = stdout
```

## Coding style and formatting

[clang-format][] is used,
and a `.clang-format` config file is present in the repo
to allow your editor to use them.

To manually apply clang-format to every non-external source file in the tree,
run this command in the source dir with a `sh`-compatible shell
(Git for Windows git-bash should be OK):

```bash
scripts/format-project.sh
```

You can optionally put something like `CLANG_FORMAT=clang-format-7` before that command
if your clang-format binary isn't named `clang-format`.
**Note that you'll typically prefer** to use something like `git clang-format`
to re-format only your changes, in case version differences in tools result in overall format changes.
The CI "style" job currently runs on Debian Bullseye, so it has clang-format-11.

[OpenHMD]: http://openhmd.net
[drm-lease]: https://haagch.frickel.club/#!drmlease%2Emd
[OpenXR]: https://khronos.org/openxr
[clang-format]: https://releases.llvm.org/7.0.0/tools/clang/docs/ClangFormat.html
[cmake-build]: https://cmake.org/cmake/help/v3.12/manual/cmake.1.html#build-tool-mode
[cmake-generate]: https://cmake.org/cmake/help/v3.12/manual/cmake.1.html
[CMake]: https://cmake.org
[mesamatrix-ext]: https://mesamatrix.net/#Version_ExtensionsthatarenotpartofanyOpenGLorOpenGLESversion

## Contributing, Code of Conduct

See `CONTRIBUTING.md` for details of contribution guidelines. GitLab Issues and
Merge Requests are the preferred way to discuss problems, suggest enhancements,
or submit changes for review. **In case of a security issue**, you should choose
the "confidential" option when using the GitLab issues page. For highest
security, you can send encrypted email (using GPG/OpenPGP) to Rylie Pavlik at
<rylie.pavlik@collabora.com> and using the associated key from
<https://keys.openpgp.org/vks/v1/by-fingerprint/45207B2B1E53E1F2755FF63CC5A2D593A61DBC9D>.

Please note that this project is released with a Contributor Code of Conduct.
By participating in this project you agree to abide by its terms.

We follow the standard freedesktop.org code of conduct,
available at <https://www.freedesktop.org/wiki/CodeOfConduct/>,
which is based on the [Contributor Covenant](https://www.contributor-covenant.org).

Instances of abusive, harassing, or otherwise unacceptable behavior may be
reported by contacting:

* First-line project contacts:
  * Rylie Pavlik <rylie.pavlik@collabora.com>
  * Frederic Plourde <frederic.plourde@collabora.com>
  * Jakob Bornecrantz <tbornecrantz@nvidia.com>
* freedesktop.org contacts: see most recent list at <https://www.freedesktop.org/wiki/CodeOfConduct/>

Code of Conduct section excerpt adapted from the
[Contributor Covenant](https://www.contributor-covenant.org), version 1.4.1,
available at
<https://www.contributor-covenant.org/version/1/4/code-of-conduct.html>, and
from the freedesktop.org-specific version of that code, available at
<https://www.freedesktop.org/wiki/CodeOfConduct/>, used under CC-BY-4.0.
