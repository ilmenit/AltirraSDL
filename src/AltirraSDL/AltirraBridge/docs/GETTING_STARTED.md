# Getting Started with AltirraBridge

AltirraBridge lets you drive AltirraSDL programmatically — frame-step
the emulator, inspect and modify CPU/memory/hardware state, capture
screenshots, inject input, and run the debugger — all from an
external process. Use it for automated testing, AI-driven gameplay,
headless rendering, reverse engineering, and any other workflow
where you'd want to script an emulator.

This document walks through the absolute minimum to get a "PING"
across the wire. For the full protocol see
[`PROTOCOL.md`](PROTOCOL.md).

## 1. Launch AltirraSDL with the bridge enabled

```sh
./AltirraSDL --bridge
```

You should see connection details on stderr:

```
[bridge] listening on tcp:127.0.0.1:54321
[bridge] token-file: /tmp/altirra-bridge-12345.token
[bridge] log-file: /tmp/altirra-bridge-12345.log
```

The port number is chosen by the OS (you can pin it with
`--bridge=tcp:127.0.0.1:6502`). The token file contains the bound
address and a 128-bit session token; any client process with read
access to that file can connect.

The log file is the first thing to ask for when a bridge script appears
to succeed but the emulator state is wrong. It records startup config,
selected firmware, state-changing bridge commands, BOOT requests,
client disconnects, and failed commands. The token itself is not written
to the persistent log.

## 2. Connect from Python

```python
from altirra_bridge import AltirraBridge

with AltirraBridge.from_token_file("/tmp/altirra-bridge-12345.token") as a:
    a.ping()
    result = a.run_frames_and_wait(60)
    print(result["reason"], result["frames_run"])
```

The Python package is in `sdk/python/`. Install with
`pip install ./sdk/python/`.

## Deadlines and recovery

The SDKs default to 30 seconds. Set Python `timeout=90` on
`from_token_file`, C `atb_set_timeout_ms(c, 90000)` or Pascal
`Bridge.TimeoutMs := 90000` before long runs. Python `None` and C/Pascal
zero disable the deadline. A timeout raises `BridgeTimeoutError`,
returns `ATB_ERR_TIMEOUT` or raises `EBridgeTimeout`, respectively.

Close the stream on a timeout or partial reply. Reconnect using the
current token file and inspect the paused state, memory or profiler
status. A command may already have taken effect. Never automatically
replay an input, memory write or profiler start. Older servers support
the legacy `FRAME` followed by `PING` barrier but cannot confirm the
completed count. Use matching server and SDK versions for the new verbs.

## 3. Connect from C

```c
#include "altirra_bridge.h"
#include <stdio.h>

int main(int argc, char** argv) {
    atb_client_t* c = atb_create();
    if (atb_connect_token_file(c, argv[1]) != ATB_OK) {
        fprintf(stderr, "%s\n", atb_last_error(c));
        return 1;
    }
    atb_ping(c);
    if (atb_run_frames_and_wait(c, 60) == ATB_OK)
        puts(atb_last_response(c));
    atb_close(c);
    return 0;
}
```

The C SDK is in `sdk/c/`. It's a single header + single .c file with
no dependencies beyond libc and Winsock. Build with the standalone
CMakeLists in `sdk/c/examples/`.

## 4. Cross-platform notes

- **Linux/macOS desktop**: works out of the box, TCP loopback by
  default. POSIX UDS is also available via `--bridge=unix:/path`.
- **Windows desktop**: works out of the box, TCP loopback by
  default. (Filesystem UDS is not supported on the Windows build.)
- **Android**: launch AltirraSDL with `--bridge=tcp:127.0.0.1:6502`
  (or any fixed port), then on the host machine run
  `adb forward tcp:6502 tcp:6502` and connect to
  `tcp:127.0.0.1:6502`. Server-side filesystem paths
  (`MEMDUMP path:...`, `SCREENSHOT path:...`) are not usable on
  Android because the host and device have different filesystems —
  use the `inline:` payload variants instead (Phase 4+).

## 5. Headless mode (no window, no audio)

For automated testing, CI, RL training pipelines and any other use
case where you want the emulator running but don't want a window
opened or audio playing, AltirraSDL has three options:

### Option A: SDL3 dummy drivers (works today, zero code changes)

SDL3 ships with `offscreen` and `dummy` drivers that allocate
trivial framebuffers and silently drop audio. Set them in the
environment before launching:

```sh
SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy ./AltirraSDL --bridge
```

The simulator runs at full host CPU speed without frame-pacer sleeps by
default, the bridge serves clients normally, no window appears, no sound
plays. Emulated PAL/NTSC timing is still preserved internally; only the
wall-clock delay between frames is removed. Add `--pacing=realtime` if
you want headless frame gates to take real PAL/NTSC time. Full-speed
headless is how the Phase 1-3 smoke tests run.

### Option B: `--headless` flag (sugar for Option A)

```sh
./AltirraSDL --bridge --headless
```

Equivalent to setting the two env vars above. The flag is a
convenience — it's stripped from argv before SDL3 init, sets the
two env vars (without overriding any user-set values), and passes
control to the normal SDL3 startup path. Same binary as the GUI
build, same dependencies, same startup path, but with headless
video/audio backends and frame-pacer sleeps disabled by default. Use
`--pacing=realtime` to keep PAL/NTSC wall-clock speed.

Use this when you want the SDL3 frontend's full feature set
(deferred actions, settings persistence, the same boot path as the
GUI) but no UI on screen.

### Option C: `AltirraBridgeServer` — lean SDK build (no SDL3 / no ImGui)

For embedding the emulator in another project where the SDL3 +
GUI dependencies are unwelcome, build the
separate `AltirraBridgeServer` target:

```sh
cmake -DALTIRRA_BRIDGE_SERVER=ON ...
cmake --build . --target AltirraBridgeServer
./src/AltirraBridgeServer/AltirraBridgeServer --bridge=tcp:127.0.0.1:6502
```

This produces a much smaller binary that links only the core
emulation libraries (`ATCPU`, `ATEmulation`, `ATDevices`, `ATIO`,
`ATAudio`, `ATNetwork`, `ATNetworkSockets`, `ATDebugger`, `ATVM`,
`ATCore`, `Kasumi`, `vdjson`, `system`) plus the bridge. No SDL3,
no ImGui, no shader stack, no display backends, no input layer,
no UI. Suitable for CI containers, headless servers, RL training
pipelines, and any environment where graphics dependencies are a
non-starter. Like `AltirraSDL --bridge --headless`, it runs emulated
frames as fast as the host CPU can produce them while preserving
internal PAL/NTSC timing by default; use `--pacing=realtime` for
wall-clock PAL/NTSC speed.

By default it is also isolated from user settings: no Windows registry
or `settings.ini` is read, and a private in-memory settings store is
used for any incidental registry probes inside the emulator. The
code-defined baseline is XL/XE, 320K, PAL, BASIC off, built-in/default
firmware, fast boot enabled, SIO acceleration enabled, and random EXE
launch delay disabled. Pass `--settings=user` only when you explicitly
want to inherit AltirraSDL settings/profile data; the server copies that
store into memory and still does not write back.

The `AltirraBridgeServer` binary speaks the **identical bridge
protocol** as `AltirraSDL --bridge` — clients written against
either binary work against the other. Differences:

- STATE_SAVE / STATE_LOAD / STATE_LIST / STATE_DROP run
  *synchronously* on both targets -- the response carries the
  outcome and no `FRAME 1` is needed. BOOT / MOUNT still run via
  the deferred-action queue on `AltirraSDL --bridge` because the
  triggered cold reset takes ~300 frames to settle; clients use
  `FRAME N` for those after the response arrives. On the headless
  `AltirraBridgeServer` they run synchronously too.
- No window-related commands (none exist in v1 anyway).
- The bridge server does not read user settings by default. Use
  `--settings=user` to opt into AltirraSDL's settings/profile data.

#### MCP server for AI clients (`--mcp`)

`AltirraBridgeServer` can also serve the embedded MCP (Model Context
Protocol) server that AltirraSDL offers under Configure System >
Emulator > MCP Server, so AI clients such as Claude Code can drive a
headless emulator:

```sh
./AltirraBridgeServer --mcp --pacing=realtime          # http://127.0.0.1:7750/mcp
./AltirraBridgeServer --mcp=7760 --mcp-token=SECRET    # custom port, token required
claude mcp add --transport http altirra http://127.0.0.1:7750/mcp
```

- `--mcp[=PORT]` listens on `http://127.0.0.1:PORT/mcp` (default port
  7750), loopback only, next to the bridge socket; both can be used at
  the same time. The URL is printed on stderr
  (`[MCP] listening on http://127.0.0.1:7750/mcp`). If the port is
  already in use the server exits with an error.
- `--mcp-token=TOKEN` requires `Authorization: Bearer TOKEN` on every
  request. Without it no token is required.
- Settings come only from these flags; AltirraSDL's saved MCP settings
  are never read or changed.
- Breakpoint notifications: subscribe to the resource
  `altirra://debugger/last-stop` (`subscriptions/listen` on protocol
  2026-07-28, `resources/subscribe` plus the session's GET event stream
  on 2025-era clients, which also receive a `notifications/message` with
  the details). It is updated whenever a breakpoint set by any client,
  the bridge or the GUI debugger stops emulation.
- Same tools, resources and protocol versions as the GUI, except
  `audio_record` (the headless build has no audio writer), which is not
  listed. Screenshots use the headless frame buffer. Without
  `--pacing=realtime`, `advance_frames` completes as fast as the host
  CPU allows; with it, `warp_speed` lifts the realtime limit on demand
  (in the GUI too).

## 5. What's next

Phase 1 covers `HELLO`, `PING`, `FRAME`, `PAUSE`, `RESUME`, `QUIT`.
The full protocol (memory access, CPU state, hardware state,
rendering, debugger, profiler, symbols, cheat finder, SIO trace)
arrives in Phases 2 through 5. See the `Phasing` section of
[`AltirraBridge/README.md`](../README.md) for the roadmap.
