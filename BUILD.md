# Building AltirraSDL

Altirra supports three independent build paths and two independent
binary targets:

| Build Path | Platform | Frontend | Build System |
|------------|----------|----------|--------------|
| **Visual Studio** | Windows | Native Win32 UI (Altirra.exe) | `.sln` |
| **CMake** | Linux, macOS, Windows | SDL3 + Dear ImGui (AltirraSDL) | CMake + `build.sh` |
| **Android** | Android | SDL3 + Dear ImGui + Touch | Gradle + CMake + NDK via `build.sh --android` |

| Target | Binary | Dependencies | Use case |
|--------|--------|--------------|----------|
| `AltirraSDL` | GUI emulator | SDL3 + Dear ImGui | End-user desktop emulator. Optional scripting via `--bridge`. |
| `AltirraBridgeServer` | Headless scripting server | SDL3 (audio only, dummy driver) | Automation, CI, AI agents, RE tooling. Same bridge protocol as `AltirraSDL --bridge`, ~30% smaller binary, no UI. Opt-in via `-DALTIRRA_BRIDGE_SERVER=ON`. See [AltirraBridge/README.md](src/AltirraSDL/AltirraBridge/README.md). |

All three build paths coexist in the same repository and do not
conflict (different output directories: `.sln` uses `out/`, CMake
uses `build/`).

### Desktop display backends

Auto checks SDL_GPU and OpenGL, with SDL_Renderer as the final fallback.
It tries OpenGL first on FreeBSD, DragonFly BSD, NetBSD and OpenBSD. See the
[renderer selection and recovery guide](docs/shader-startup-recovery.md).
Set `ALTIRRA_DISPLAY_BACKEND=opengl` to request OpenGL or `sdlrenderer` to
test the compatibility backend. The renderer can also be selected persistently
from **View > Renderer** in the Desktop interface and **Settings > Display** in
the Gaming interface. Changes apply on the next launch. Use `--renderer auto`,
`--renderer sdlgpu`, `--renderer opengl`, or
`--renderer sdlrenderer` for a one-launch command-line override.

## Build Directory Convention

All CMake build trees live under `build/<name>` or `build/<preset>`.
Do not create root-level `build-*` directories for new scripts, docs,
or CI jobs. Examples:

- `build/linux-release`
- `build/linux-libretro`
- `build/lobby`
- `build/tests`
- `build/bridge-package-linux`

Tool-owned output directories are exceptions, for example Gradle's
`android/app/build`. Shared caches under `build/_deps` and helper
tools under `build/_tools` are also allowed because they are not CMake
build trees. Older local directories such as `build-lobby`,
`build-tests`, and `build-libretro` are disposable scratch trees and can
be removed after equivalent builds are recreated under `build/`.

## Upstream Baseline

This tree is based on upstream Altirra 4.50 test32 source, with the
SDL3/CMake frontend and cross-platform adaptations layered on top.

---

## Quick Start (build.sh)

The `build.sh` script automates the CMake workflow on all platforms.

### Requirements

- CMake 3.24 or newer
- A C++23 compiler
- A Make-compatible build tool for the bundled FFmpeg/libx264 build
- Git (used to fetch bundled dependencies)
- Linux/macOS desktop builds: `pkg-config` (used to configure the bundled
  FFmpeg/libx264 MP4 recording support)

On macOS with Homebrew:

```bash
brew install pkg-config
```

On Debian or Ubuntu:

```bash
sudo apt install pkg-config
```

SDL3, SDL3_image, Dear ImGui, FFmpeg, and libx264 are fetched automatically
when needed. Fetching SDL3 supplies its source code, but Linux system headers
for its platform backends must still be installed. CMake validates SDL 3.4's
required X11 feature headers before configuring SDL and reports all missing
packages in one error. To build without FFmpeg/libx264 and MP4 recording, pass
`--cmake "-DALTIRRA_ENABLE_FFMPEG_RECORDING=OFF"`.

```bash
# Build release for current platform
./build.sh

# Build debug
./build.sh --debug

# Build + create distributable archive
./build.sh --package

# Build + binary archive + source archive
./build.sh --package --source

# Clean rebuild
./build.sh --clean --package
```

**On Windows**, run from **Git Bash**, **MSYS2**, or **WSL**.

### Output

| File | Contents |
|------|----------|
| `build/<preset>/src/AltirraSDL/AltirraSDL` | Executable (SDL3 statically linked in) |
| `build/<preset>/AltirraSDL-<ver>-<platform>.zip` | Binary distribution (with `--package`) |
| `build/<preset>/build-version.txt` | Version, build timestamp, and commit used by the About dialog |
| `build/<preset>/AltirraSDL-<ver>-macos.dmg` | macOS disk image (with `--package`, macOS only) |
| `build/linux/AltirraSDL-<ver>-linux-<arch>.AppImage` | Linux AppImage (with `--appimage`) |
| `build/<preset>/AltirraSDL-<ver>-src.tar.gz` | Source archive (with `--source`) |

The CI workflows rename the macOS `.zip` / `.dmg` to include the CPU
architecture (e.g. `AltirraSDL-<ver>-macos-arm64.dmg`) before
uploading release artifacts. Nightly release assets use stable names such as
`AltirraSDL-nightly-android-arm64-v8a.apk`,
`AltirraSDL-nightly-linux-x86_64.AppImage`, and
`AltirraSDL-nightly-macos-arm64.zip`,
`AltirraSDL-nightly-macos-arm64.dmg`,
`AltirraSDL-nightly-windows-x86_64.zip`, and
`AltirraSDL-nightly-wasm.zip`; versioned releases keep their version in the
filename. Local `./build.sh --package` output keeps the versioned names shown
above.

By default SDL3 and SDL3_image are linked statically (see
`-DALTIRRA_STATIC_SDL3=ON`, on by default for desktop), so the binary
archive contains the self-contained executable and data files:

On Linux and macOS, the default desktop presets also enable static
FFmpeg + libx264 recording support, so AltirraSDL includes MP4
recording by default. On Windows SDL3 builds this path currently
requires a prebuilt static FFmpeg prefix passed with
`-DALTIRRA_FFMPEG_ROOT=...`.
```
AltirraSDL-4.50.32-linux.zip
    AltirraSDL          (executable — SDL3 + SDL3_image linked in)
    build-version.txt    (version, build timestamp, and commit)
    Copying             (GPL v2+ license)
    extras/
        customeffects/  (shader/effect presets)
        sampledevices/  (custom device examples)
        deviceserver/   (Python scripts)
        readme.txt
```

To fall back to shared-library SDL3 (drops libSDL3.so / SDL3.dll /
libSDL3.0.dylib next to the binary for easy upgrade), pass
`-DALTIRRA_STATIC_SDL3=OFF` via `--cmake`.

### All Options

| Option | Description |
|--------|-------------|
| `--release` | Release build (default) |
| `--debug` | Debug build |
| `--package` | Create distributable archive after build |
| `--source` | Also create source archive (requires `--package`) |
| `--clean` | Remove build directory before configuring |
| `--native` | Windows only: build core libraries for use with Visual Studio `.sln` |
| `--jobs N` or `-jN` | Override parallel job count (default: all cores) |
| `--fetch-sdl3` | Force bundled SDL3 source (already implied by the default static desktop build) |
| `--system-sdl3` | Require an installed SDL3 >= 3.4 and use shared linkage; never fall back to FetchContent |
| `--cmake "ARGS"` | Pass extra arguments to CMake configure |
| `--cmake "-DALTIRRA_BRIDGE_SERVER=ON"` | Also build the headless `AltirraBridgeServer` target. `build.sh` does not wire this up as a dedicated flag — pass it through via `--cmake`. See the [AltirraBridge section](#altirrabridge-optional--scripting--automation) below. |
| `--help` | Show help |

---

## AltirraBridge (optional — scripting / automation)

AltirraBridge is a JSON-over-socket scripting interface for
AltirraSDL plus a headless lean build (`AltirraBridgeServer`)
intended for automation, CI testing, and AI-driven workflows.
Two SDKs ship with it: **Python** (stdlib only — `altirra_bridge`
package) and **C** (single-file `altirra_bridge.h` / `.c`).

See [`src/AltirraSDL/AltirraBridge/README.md`](src/AltirraSDL/AltirraBridge/README.md)
for the full overview, [`docs/PROTOCOL.md`](src/AltirraSDL/AltirraBridge/docs/PROTOCOL.md)
for the wire contract, and [`docs/COMMANDS.md`](src/AltirraSDL/AltirraBridge/docs/COMMANDS.md)
for the per-command reference.

### Downloading a prebuilt package (recommended)

If you just want to use the bridge, **don't build it yourself**.
Every push to `main` produces cross-platform packages for Linux
x86_64, macOS arm64, and Windows x86_64 on the
[`nightly-bridge`](https://github.com/ilmenit/AltirraSDL/releases/tag/nightly-bridge) release.
Each archive is self-contained: headless server binary, both SDKs,
docs, prebuilt C example binaries, RE case studies, and the
Claude Code skill. No compilation, no install.

```sh
# Linux / macOS
tar xzf AltirraBridge-*-linux-x86_64.tar.gz
cd AltirraBridge-*/
./AltirraBridgeServer --bridge=tcp:127.0.0.1:0

# Windows
Expand-Archive AltirraBridge-*-windows-x86_64.zip
cd AltirraBridge-*/
.\AltirraBridgeServer.exe --bridge=tcp:127.0.0.1:0
```

On startup the server prints the token file and a persistent diagnostic
log path. Keep that log when reporting bridge issues; it records startup
profile/firmware selection, state-changing commands, BOOT requests,
client disconnects, and failed commands. The session token is not
written to the persistent log.

### Building the bridge from source

The bridge is a plain CMake option. Configure with
`-DALTIRRA_BRIDGE_SERVER=ON` and build the `AltirraBridgeServer`
target:

```bash
# Linux / macOS
cmake -S . -B build/bridge-server -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DALTIRRA_BRIDGE_SERVER=ON
cmake --build build/bridge-server --target AltirraBridgeServer -j$(nproc)
./build/bridge-server/src/AltirraBridgeServer/AltirraBridgeServer --bridge=tcp:127.0.0.1:0
```

```pwsh
# Windows (from Developer PowerShell for VS)
cmake -S . -B build/bridge-server -G Ninja `
      -DCMAKE_BUILD_TYPE=Release `
      -DALTIRRA_BRIDGE_SERVER=ON
cmake --build build/bridge-server --target AltirraBridgeServer
.\build\bridge-server\src\AltirraBridgeServer\AltirraBridgeServer.exe --bridge=tcp:127.0.0.1:0
```

The `AltirraBridge` module inside `AltirraSDL` is always built —
it's how `AltirraSDL --bridge` exposes the same protocol. Opt out
with `-DALTIRRA_BRIDGE=OFF` if you want a bridge-free
`AltirraSDL` binary; the bridge code is then excluded from the
link entirely.

### Building the C example binaries

The C examples have their own standalone CMake project so users
who only download the SDK can build them in isolation. Three of
the four examples are libc-only; `04_paint` requires SDL3 for the
interactive window. If SDL3 is not found, the CMake configure
prints a status and skips `04_paint` — the others still build.

```bash
# With system SDL3 (brew install sdl3, libsdl3-dev, etc.)
cmake -S src/AltirraSDL/AltirraBridge/sdk/c/examples \
      -B build/bridge-c-examples \
      -DCMAKE_BUILD_TYPE=Release
cmake --build build/bridge-c-examples

# Or point at the bridge build's FetchContent'd SDL3
cmake -S src/AltirraSDL/AltirraBridge/sdk/c/examples \
      -B build/bridge-c-examples \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH="$PWD/build/bridge-server/_deps/sdl3-build"
cmake --build build/bridge-c-examples
```

Binaries land next to the build directory (`01_ping`,
`02_peek_regs`, `03_input`, `04_paint`). On Linux the 04_paint
binary has `RUNPATH=$ORIGIN`, so dropping `libSDL3.so.0` next to
it is enough to run without a system SDL3 install. On macOS the
prebuilt release bundles SDL3 with `install_name_tool`. On
Windows, `SDL3.dll` goes next to `04_paint.exe`.

### Using the Python SDK

The Python SDK is pure stdlib (`socket` + `json`). There is no
`pip install` step — just put `sdk/python/` on `PYTHONPATH`:

```sh
export PYTHONPATH=src/AltirraSDL/AltirraBridge/sdk/python
python3 -c "
from altirra_bridge import AltirraBridge
with AltirraBridge.from_token_file('/tmp/altirra-bridge-12345.token') as a:
    a.boot('/path/to/game.xex'); a.frame(120)
    open('frame.png','wb').write(a.screenshot())
"
```

The package also ships three higher-level modules for reverse
engineering: `altirra_bridge.loader` (XEX parser),
`altirra_bridge.project` (persistent RE project state), and
`altirra_bridge.asm_writer` (MADS source exporter). See
the [Python SDK guide](src/AltirraSDL/AltirraBridge/sdk/python/README.md)
for usage and examples.

### Installing the Claude Code skill

If you drive the bridge from Claude Code, the bundled
`altirra-bridge` skill teaches the agent how to use the SDK:

```sh
python -m altirra_bridge.install_skills           # ./.claude/skills/
python -m altirra_bridge.install_skills --user    # ~/.claude/skills/
```

---

## Prerequisites

### Linux (Debian/Ubuntu)

```bash
sudo apt install cmake build-essential git pkg-config ninja-build \
  libx11-dev libxext-dev libxcursor-dev libxi-dev libxfixes-dev \
  libxrandr-dev libxss-dev libxtst-dev
```

For all SDL Linux backends, also install the applicable audio, Wayland, input,
and graphics development packages listed in SDL's `docs/README-linux.md`.
The packages above are the X11 set SDL 3.4 requires when those default-enabled
features are compiled.

### Linux (Fedora)

```bash
sudo dnf install cmake gcc-c++ git pkgconf-pkg-config ninja-build \
  libX11-devel libXext-devel libXcursor-devel libXi-devel libXfixes-devel \
  libXrandr-devel libXScrnSaver-devel libXtst-devel
```

`SDL3-devel` is not required by the default build because Altirra fetches and
statically links its pinned SDL version. It is useful with
`./build.sh --system-sdl3`, which delegates backend configuration to Fedora's
SDL package.

### macOS

```bash
brew install cmake ninja pkg-config
```

The default build fetches SDL. For faster iteration with Homebrew SDL, install
`sdl3 sdl3_image` and use `./build.sh --system-sdl3`.

### Windows (for CMake/SDL3 build)

The default build fetches SDL3 and SDL3_image; Git and a supported Visual
Studio toolchain are sufficient. To use a package-manager SDL instead, install
SDL3 through vcpkg, set `SDL3_DIR` or `CMAKE_PREFIX_PATH`, and configure with
`-DALTIRRA_STATIC_SDL3=OFF -DALTIRRA_REQUIRE_SYSTEM_SDL3=ON`.

On every platform, `ALTIRRA_REQUIRE_SYSTEM_SDL3=ON` is intentionally strict:
CMake fails if SDL >= 3.4 cannot be found instead of silently switching back
to a downloaded dependency.

### Windows (for Visual Studio native build)

- Visual Studio 2022 v17.14+ (v143 toolset)
- Windows 11 SDK (10.0.26100.0+)
- MADS 2.1.0+ (6502 assembler, for kernel ROM — optional)

Dear ImGui is fetched automatically via CMake FetchContent (no manual
install needed).

---

## CMake Build (manual)

If you prefer not to use `build.sh`, use CMake presets directly:

```bash
# Linux
cmake --preset linux-release
cmake --build build/linux-release -j$(nproc)
./build/linux-release/src/AltirraSDL/AltirraSDL

# macOS
cmake --preset macos-release
cmake --build build/macos-release -j$(sysctl -n hw.ncpu)

# Windows SDL (from Developer Command Prompt)
cmake --preset windows-sdl-release
cmake --build build/windows-sdl-release --config Release
```

### Available Presets

| Preset | Platform | Type |
|--------|----------|------|
| `linux-debug` | Linux | Debug |
| `linux-release` | Linux | Release |
| `macos-debug` | macOS | Debug |
| `macos-release` | macOS | Release |
| `windows-sdl-debug` | Windows | Debug (SDL3) |
| `windows-sdl-release` | Windows | Release (SDL3) |
| `windows-libs-only` | Windows | Core libraries only (no frontend) |
| `wasm-debug` | Browser (Emscripten) | Debug |
| `wasm-release` | Browser (Emscripten) | Release |

### Package Target

To create a distributable folder:

```bash
cmake --build build/linux-release --target package_altirra
# Creates: build/linux-release/AltirraSDL-4.50.32/
```

### Install Target

For system-wide installation (FHS layout):

```bash
cmake --install build/linux-release --prefix /usr/local
# Installs: /usr/local/bin/AltirraSDL
#           /usr/local/share/altirra/extras/
```

---

## Android Build

### Prerequisites

1. **Java JDK 17+** — required by sdkmanager and Gradle
2. **Android SDK** with command-line tools
3. **SDK components** installed via sdkmanager

```bash
# 1. Install Java
# Fedora:
sudo dnf install java-latest-openjdk-devel
# Debian/Ubuntu:
sudo apt install openjdk-21-jdk
# macOS:
brew install openjdk

# 2. Install Android SDK (if not using Android Studio)
mkdir -p ~/Android/Sdk/cmdline-tools
cd ~/Android/Sdk/cmdline-tools
# Download from: https://developer.android.com/studio#command-line-tools-only
unzip commandlinetools-*_latest.zip
mv cmdline-tools latest

# 3. Set environment (add to ~/.bashrc or ~/.zshrc)
export ANDROID_HOME=$HOME/Android/Sdk
export PATH=$PATH:$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools

# 4. Install SDK components
sdkmanager --install \
    'platforms;android-36' \
    'ndk;28.2.13676358' \
    'build-tools;36.0.0'
sdkmanager --licenses
```

### Build

```bash
./build.sh --android                # debug APK
./build.sh --android --release      # release APK
./build.sh --android --release --sign  # release APK, signed with debug keystore
./build.sh --android --clean        # clean + rebuild

# Or auto-install SDK components + build:
./build.sh --setup-android
```

### Output

```
android/app/build/outputs/apk/debug/app-debug.apk
android/app/build/outputs/apk/release/app-release-unsigned.apk
```

### Install

**Via USB (ADB):**

```bash
adb install -r <path-to-apk>
```

**Via file transfer (release APK):**

The release APK is unsigned and must be signed before Android will
install it. The easiest way is to use the `--sign` flag:

```bash
./build.sh --android --release --sign
```

This automatically creates a debug keystore (at `~/.altirra-debug.jks`)
on first use and signs the APK. Then copy the signed APK to your phone
and open it. You will need to
enable **Install from unknown sources** in Android settings (Settings →
Security, or Settings → Apps → Special access → Install unknown apps).

The debug APK (`app-debug.apk`) is already signed with the Android debug
key and can be installed directly.

### Troubleshooting

The build script validates all dependencies and prints install
instructions if anything is missing. Common issues:

- **Java package not found** — package names vary by distro. Search
  with `dnf search openjdk-devel` or `apt search openjdk`. Any JDK >= 17 works.
- **`Unsupported class file major version`** — Gradle is too old for
  your Java. Update `distributionUrl` in
  `android/gradle/wrapper/gradle-wrapper.properties`.
- **NDK version mismatch** — install the NDK version shown in the error
  via `sdkmanager --install 'ndk;<version>'`.

---

## macOS Distribution

The macOS build path has two distinct modes — **dev mode** (fast
iteration against a system SDL3) and **distribution mode** (a
self-contained `.app` bundle + `.dmg`).

### Dev mode — fast iteration

```bash
brew install cmake sdl3 sdl3_image
./build.sh --system-sdl3
open build/macos-release/src/AltirraSDL/AltirraSDL.app
```

`./build.sh --system-sdl3` links the executable against the
Homebrew-installed SDL3 (via `find_package`). The `.app` runs fine on
your machine but is **not** redistributable — the Mach-O load commands
reference absolute Homebrew paths (`/opt/homebrew/opt/sdl3/lib/...`),
so copying the `.app` to another Mac may fail at launch with "Library
not loaded" (unless that Mac happens to have Homebrew SDL3 installed
at the same prefix). The CMake configure step prints a `[macOS]`
warning block reminding you of this when a system SDL3 is detected.

#### Joystick / gamepad input from terminal launches

On macOS 14+, launching the bare Mach-O directly from a terminal
(`./AltirraSDL.app/Contents/MacOS/AltirraSDL`) makes
GameController.framework attribute permissions to the parent shell
instead of to AltirraSDL. The shell's bundle has no
`NSGameControllerUsageDescription`, so `gamecontrollerd` silently
refuses to enumerate USB / Bluetooth / MFi / Xbox / DualShock /
DualSense pads — `SDL_GetGamepads()` returns 0 and joystick port
mapping has nothing to bind. Launches via Finder, drag-and-drop, or
`open -a` are unaffected because LaunchServices makes AltirraSDL
itself the responsible process. See [issue #62][issue-62] for the
full diagnosis.

Two equivalent dev-iteration workflows are supported:

```bash
# Option 1 — wrapper script: re-launches via LaunchServices and
# reattaches stdout/stderr to the current terminal.  Full
# GameController.framework support, including MFi-only pads.
./scripts/altirra-macos-dev.sh [boot-image]

# Option 2 — bare Mach-O with the IOKit fallback enabled.  Skips the
# LaunchServices hop entirely (fastest) at the cost of disabling SDL3's
# MFi driver — IOKit HID is sufficient for every common USB / Bluetooth
# pad in the joystick-port use case.
ALTIRRA_MACOS_FORCE_IOKIT=1 \
    ./build/macos-release/src/AltirraSDL/AltirraSDL.app/Contents/MacOS/AltirraSDL
```

The `open` command (no script) also works and is the canonical
"end-user" launch — `open -a Altirra` from anywhere will pick up
controllers correctly without any extra flags.

[issue-62]: https://github.com/ilmenit/AltirraSDL/issues/62

### Distribution mode — self-contained .app + DMG

```bash
./build.sh --release --package
```

By default (`-DALTIRRA_STATIC_SDL3=ON`), SDL3 and SDL3_image are built
from source as static libraries and linked directly into the Mach-O
binary, so there is no `libSDL3.0.dylib` / `libSDL3_image.0.dylib`
sidecar in the bundle. The `--package` flag additionally forces
FetchContent (redundant with the static default, but retained for
users who build shared via `-DALTIRRA_STATIC_SDL3=OFF`) so the archive
is never linked against a Homebrew path.

Outputs in `build/macos-release/`:

| File | Contents |
|------|----------|
| `AltirraSDL-<ver>-macos-<arch>.zip` | Portable archive — unzip anywhere |
| `AltirraSDL-<ver>-macos-<arch>.dmg` | Drag-to-Applications disk image |

Both archives contain the exact same `AltirraSDL-<ver>/` folder:

```
AltirraSDL-<ver>/
    AltirraSDL.app/
        Contents/
            Info.plist              (NSGameControllerUsageDescription, etc.)
            MacOS/
                AltirraSDL          (Mach-O executable, ad-hoc codesigned,
                                     SDL3 + SDL3_image linked statically)
                fonts/
            Resources/
    extras/
        customeffects/
        sampledevices/
        deviceserver/
    Copying
```

The `.app` is ad-hoc codesigned by the `package_altirra` CMake target
so macOS 14+ grants `GameController.framework` access (required for
USB / Bluetooth / MFi / DualShock / DualSense / Xbox pad enumeration).
Users still see the standard Gatekeeper "unidentified developer"
prompt on first launch — right-click → Open to bypass. For notarized
releases a paid Apple Developer ID would be required; the nightly and
tagged releases are ad-hoc signed only.

### What the CI does

`.github/workflows/macos.yml` runs `./build.sh --release --package` on
`macos-26` (Apple Silicon), then verifies both archives
with sanity checks: the zip is inspected with `cmake -E tar tf` and
the DMG is mounted with `hdiutil attach` to confirm the
`AltirraSDL.app/Contents/MacOS/AltirraSDL` binary and the `altirra.icns`
icon are present. With the
static default no `libSDL3*.dylib` is expected in the bundle (the CI
prints a warning if one slips through). Both archives are uploaded as
a single artifact and attached to the rolling `nightly` prerelease
(on push to `main`) or the tagged release (on `v*` tag push).

---

## Visual Studio Native Build (Windows)

The native Win32 build produces the traditional `Altirra.exe` with full
Win32 UI, Direct3D display, and WASAPI audio. This is the primary build
path on Windows and does not use CMake.

### Steps

1. Open `src/Altirra.sln` in Visual Studio 2022
2. Set startup project to **Altirra**
3. **First build must be Release x64** — this compiles the Asuka build tool
   used by other configurations
4. Then build any configuration:
   - **Debug** — unoptimized, full debug info
   - **Profile** — optimized with debug info
   - **Release** — fully optimized with LTCG

Output goes to `out/`. Intermediates to `obj/`.

### Solution Files

| Solution | Contents |
|----------|----------|
| `src/Altirra.sln` | Main emulator (32 projects) |
| `src/AltirraRMT.sln` | Raster Music Tracker plugins |
| `src/ATHelpFile.sln` | Help file (requires .NET 4.8, HTML Help 1.4) |

### Local Overrides

Place `.props` files in `localconfig/active/` to override build settings
without modifying tracked files. See `localconfig/example/` for templates.

MADS assembler path can be overridden via the `ATMadsPath` property in
`localconfig/active/Altirra.local.props`.

### Release Packaging (Windows native)

```bash
py release.py    # From VS Developer Command Prompt
```

Requires Python 3.10+, 7-zip, AdvanceCOMP. Produces:
- `Altirra-<ver>.zip` — Binary distribution
- `Altirra-<ver>-src.7z` — Source archive

---

## WebAssembly Build (experimental, browser target)

AltirraSDL can be compiled to WebAssembly via Emscripten for browser-
based hosting — useful for embedding the emulator on an Atari 8-bit
archive page ("click to run this game"), running in classrooms that
disallow installs, or smoke-testing a commit from a URL.

**Status:** experimental. Netplay and AltirraBridge scripting are
automatically disabled (the browser has no UDP sockets or OS-level scripting
endpoint). Rendering goes
through SDL3's `SDL_Renderer` on WebGL2 — screen FX / CRT shaders are
not available. Everything else works, including the full Desktop UI,
System Configuration sidebar, debugger, game library, and mobile /
touch UI on mobile browsers.

### Prerequisites

- **Emscripten SDK** — tested against emsdk `5.0.6`.
  Install via:

  ```bash
  git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
  cd ~/emsdk
  ./emsdk install 5.0.6
  ./emsdk activate 5.0.6
  ```

- **CMake ≥ 3.24**, Python 3, a POSIX shell.
- Any 64-bit host (Linux, macOS, Windows with WSL or native
  PowerShell); Emscripten cross-compiles from all three.

### Build

```bash
source ~/emsdk/emsdk_env.sh   # puts emcc / emcmake on PATH

cmake --preset wasm-release
cmake --build --preset wasm-release -j"$(nproc)"
```

Build outputs land in `build/wasm-release/src/AltirraSDL/`:

- `AltirraSDL.js`   — Emscripten loader (~1 MB)
- `AltirraSDL.wasm` — compiled emulator (~10–20 MB)
- `index.html`      — auto-generated browser shell with upload UI

### Run locally

Browsers refuse to fetch `.wasm` over `file://`, so serve the output
directory from any static HTTP server:

```bash
python3 -m http.server 8080 -d build/wasm-release/src/AltirraSDL
# then open http://localhost:8080/
```

Or via Emscripten's convenience runner:

```bash
emrun --no_browser --port 8080 build/wasm-release/src/AltirraSDL/
```

### Using the site

1. Wait for "Running" in the header bar (first load compiles the
   wasm; subsequent loads are cache hits).
2. Click **Upload Game…** to pick an `.xex` / `.atr` / `.car` / `.cas`
   / `.zip` — file contents are written into the browser's per-origin
   IndexedDB (`/persist/games/…` in the virtual filesystem) and
   persist across reloads.
3. Click **Upload Firmware…** if you want to use a real OS-B ROM
   rather than the built-in replacement kernel. Firmware uploads go
   to `/persist/firmware/`.
4. **Save Library** flushes the virtual filesystem to IndexedDB —
   normally this happens automatically after every upload, but the
   button is there for belt-and-suspenders.
5. Drag-and-drop works anywhere on the canvas.

### Hosting

The bundle is three static files (`index.html`, `AltirraSDL.js`,
`AltirraSDL.wasm`), no server-side code, no special headers. It works
out of the box on GitHub Pages, Netlify, S3 + CloudFront, a local
Nginx, a `python3 -m http.server`, or any other static host.

A CI workflow (`.github/workflows/wasm.yml`) automatically:

- Builds `wasm-release` on every push to `main`, `net-play`, and
  `WASM-target` (and on PRs / tags).
- Packages the three files into `AltirraSDL-<version>-wasm.zip`, then the
  nightly publisher renames it to `AltirraSDL-nightly-wasm.zip` before
  attaching it to the rolling `nightly` GitHub Release. Tagged releases keep
  the versioned filename.
- Deploys the bundle to GitHub Pages on every `main` push — see
  https://ilmenit.github.io/AltirraSDL/

Enabling GitHub Pages is a one-time repo setting: **Settings → Pages
→ Source: GitHub Actions** (no branch required — the workflow
uploads a Pages artifact directly).

### Limitations

- No netplay (the browser cannot open UDP sockets and the design
  requires COOP/COEP headers which most static hosts don't set).
- No AltirraBridge scripting server (no OS-level IPC endpoint).
- Single-threaded: long background scans (palette solver, large
  game library) run on the main loop via a per-frame budget rather
  than a worker thread; they take a few extra frames but don't
  freeze the UI.
- Audio requires a user gesture to start (browser autoplay policy)
  — the first click on the canvas unblocks the AudioContext.

---

## Using Both Build Paths

The Visual Studio `.sln` and CMake builds are fully independent:

| | Visual Studio | CMake |
|---|---|---|
| **Source directory** | `src/Altirra.sln` | `CMakeLists.txt` (root) |
| **Output** | `out/` | `build/<preset>/` |
| **Intermediates** | `obj/`, `lib/` | `build/<preset>/` |
| **Frontend** | Native Win32 | SDL3 + Dear ImGui |
| **Emulation core** | Same source files | Same source files |

On Windows, you can build both:
- Native `Altirra.exe` via Visual Studio
- SDL3 `AltirraSDL.exe` via `./build.sh` or CMake

The `windows-libs-only` preset builds just the core emulation libraries
via CMake, which can be useful for testing that the core compiles with
different compilers (GCC/Clang on Windows).
