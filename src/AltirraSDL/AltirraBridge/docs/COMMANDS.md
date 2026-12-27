# AltirraBridge Command Reference

Quick-reference for every wire command, with Python and C SDK
examples. For full request/response schemas and field semantics see
[`PROTOCOL.md`](PROTOCOL.md).

| Group        | Commands |
|--------------|----------|
| [Lifecycle](#lifecycle)               | `HELLO`, `PING`, `PAUSE`, `RESUME`, `FRAME`, `FRAME_STATUS`, `RUN_UNTIL`, `CYCLES`, `SCANLINES`, `CLOCK`, `WARP`, `POKEY_TRACE`, `QUIT` |
| [State read](#state-read)             | `REGS`, `PEEK`, `PEEK16`, `ANTIC`, `GTIA`, `POKEY`, `PIA`, `DLIST`, `HWSTATE`, `PALETTE`, `PALETTE_LOAD_ACT`, `PALETTE_RESET`, `SCREEN_TEXT` |
| [State write & input](#state-write--input) | `POKE`, `POKE16`, `HWPOKE`, `MEMDUMP`, `MEMLOAD`, `JOY`, `KEY`, `KEYRAW`, `TYPE`, `CONSOL`, `BOOT`, `BOOT_BARE`, `MOUNT`, `COLD_RESET`, `WARM_RESET`, `CONFIG`, `DEVICE_LIST`, `DEVICE_GET`, `DEVICE_SET`, `DEVICE_REMOVE`, `DEVICE_CLEAR` |
| [Save states](#save-states)           | `STATE_SAVE`, `STATE_LOAD`, `STATE_LIST`, `STATE_DROP` |
| [Rendering](#rendering)               | `SCREENSHOT`, `RAWSCREEN`, `RENDER_FRAME` |
| [Debugger introspection](#debugger-introspection) | `DISASM`, `HISTORY`, `EVAL`, `CALLSTACK`, `MEMMAP`, `BANK_INFO`, `CART_INFO`, `PMG`, `AUDIO_STATE` |
| [Breakpoints](#breakpoints)           | `BP_SET`, `BP_CLEAR`, `BP_CLEAR_ALL`, `BP_LIST`, `WATCH_SET` |
| [Symbols & search](#symbols--search)  | `SYM_LOAD`, `SYM_RESOLVE`, `SYM_LOOKUP`, `MEMSEARCH` |
| [Profiler](#profiler)                 | `PROFILE_START`, `PROFILE_STOP`, `PROFILE_STATUS`, `PROFILE_DUMP`, `PROFILE_DUMP_TREE` |
| [Verifier](#verifier)                 | `VERIFIER_STATUS`, `VERIFIER_SET` |

---

## Lifecycle

```python
from altirra_bridge import AltirraBridge

with AltirraBridge.from_token_file("/tmp/altirra-bridge-12345.token") as a:
    a.ping()           # liveness
    a.frame(60)        # run 60 frames then re-pause
    a.pause()
    a.resume()
    a.warp(True)       # warp speed on (a.warp() just reads)
    a.quit()           # tells the server to exit
```

```c
#include "altirra_bridge.h"
atb_client_t* c = atb_create();
atb_connect_token_file(c, "/tmp/altirra-bridge-12345.token");
atb_ping(c);
atb_frame(c, 60);
atb_warp(c, 1);        /* warp on; 0 = off, -1 = read */
atb_quit(c);
atb_close(c);
```

## Run to a game update and inspect changes

With a game loaded, replace the example addresses with the update routine
and player variables from its symbol map.

```python
stop = a.run_until(120, pc=0x207a, memory=[(0x80, 2)], history=8)
print(stop["reason"], stop["frames_run"], stop["pc"])
if stop["reason"] == "pc":
    print(stop["memory"], stop["history"]["rows"])
else:
    print("Target not reached", stop.get("breakpoint_id"))
```

The snapshot includes registers by default. Use `cpu=False` to omit them.
Set `changed_only=False` to inspect unchanged bytes too. The history
belongs to this run and recording is restored automatically. For a
frame-only run use `a.run_frames_and_wait(60)`. Plain `a.frame(60)`
acknowledges the request immediately. Follow it with `a.frame_status()`
to detect an early stop.

```c
/* Results are JSON in atb_last_response(c) on ATB_OK. */
atb_run_until(c, 120, 0x207a, "$80:2", 1, 8, 1);
atb_run_frames_and_wait(c, 60);
atb_history_ex(c, 16, 1, "pc,op", 0x2000, 0x3000);
```

Enable continuous history first for standalone queries. For example,
use `a.config("history","true")`, run the program, then request
`a.history_compact(16, fields="pc,op", pc_start=0x2000, pc_end=0x3000)`.

## Sub-frame music validation

```python
# Configure and boot the XEX first, then pause at the intended capture start.
a.pause()
baseline = a.pokey_trace_start()
a.scanlines(78)                  # 1/4 PAL frame; 114 cycles per scanline
clock = a.clock()                # completion barrier
assert clock["step_completed"]
batch = a.pokey_trace_read()
assert batch["valid"]           # rejects overflow or baseline replacement
writes = batch["events"]        # ordered {tick, chip, reg, value}
while batch["queued"]:
    batch = a.pokey_trace_read()
    assert batch["valid"]
    writes.extend(batch["events"])
a.cycles(1)                      # single machine cycle, including DMA time
a.clock()                        # wait until the cycle has completed
a.pokey_trace_stop()             # unread events can still be drained
```

Repeat stepping/draining for the desired capture length. Both stepping
commands acknowledge immediately and gate the next command. Scanline
stepping retains beam X; it does not round to a scanline boundary.
`clock()` reports an early debugger stop with `step_completed=false`.
The trace preserves updates that register polling could miss, even within
one scanline; it is independent of host audio latency. See
[the wire contract](PROTOCOL.md#cycles-n-scanlines-n-clock) for limits,
trace lifecycle, and SAP-R comparison semantics.

C: `atb_cycles`, `atb_scanlines`, `atb_clock`, `atb_pokey_trace_start`,
`atb_pokey_trace_read`, `atb_pokey_trace_stop`, `atb_pokey_trace_status`;
JSON payloads are available through `atb_last_response`.
Pascal: `Cycles`, `Scanlines`, `Clock`, `PokeyTraceStart`,
`PokeyTraceRead`, `PokeyTraceStop`, `PokeyTraceStatus`.

## State read

```python
regs   = a.regs()                       # {'PC':'$e477', 'A':'$ff', ..., 'cycles':...}
data   = a.peek(0x600, 64)              # bytes
word   = a.peek16(0xfffc)               # int (reset vector)
hw     = a.hwstate()                    # CPU + ANTIC + GTIA + POKEY + PIA in one trip
pal    = a.palette()                    # 768-byte RGB palette
dlist  = a.dlist()                      # decoded display list entries
```

```c
atb_cpu_state_t s; atb_regs(c, &s);
unsigned char buf[64]; atb_peek(c, 0x600, 64, buf);
unsigned int w; atb_peek16(c, 0xfffc, &w);
unsigned char rgb[768]; atb_palette(c, rgb);
```

## State write & input

```python
a.poke(0x80, 0xab)
a.memload(0x4000, open("loader.bin", "rb").read())
data = a.memdump(0x4000, 0x100)
a.joy(0, "upright", fire=True)
a.key("A", shift=True)                  # types capital A
a.key_raw("ESC"); a.frame(6); a.key_raw("ESC", down=False)   # matrix, for IRQ-off pollers
a.consol(start=True)
a.boot("/path/to/game.xex"); a.frame(240)   # wait for OS boot + XEX load
```

```c
atb_poke(c, 0x80, 0xab);
atb_memload(c, 0x4000, loader_bytes, loader_len);
unsigned char dump[256]; atb_memdump(c, 0x4000, 256, dump);
atb_joy(c, 0, "upright", 1);
atb_key(c, "A", 1, 0);
atb_key_raw(c, "ESC", 1, 0, 0); atb_frame(c, 6); atb_key_raw(c, "ESC", 0, 0, 0);
atb_consol(c, 1, 0, 0);
atb_boot(c, "/path/to/game.xex"); atb_frame(c, 120);
```

## Save states

All save-state commands run *synchronously* -- no `frame(1)` dance
is required. Three destinations are supported:

| Mode   | Use when                                                       |
|--------|----------------------------------------------------------------|
| Path   | long-lived snapshots, cross-session persistence, file sharing  |
| Slot   | session-scope checkpoint/rewind loops (no disk I/O)            |
| Inline | client and server don't share a filesystem (Android, ssh)      |

The blob format is byte-identical across modes: a slot can be
dumped to disk after the fact, a file can be slurped into a slot
for fast reuse.

`STATE_LOAD` **preserves pause state** -- a paused simulator stays
paused, a running simulator stays running. Call `RESUME` afterwards
if you want execution.

```python
# --- Path mode (backward-compatible) ---
a.state_save("/tmp/session.altstate2")
a.state_load("/tmp/session.altstate2")

# --- Slot mode (in-memory, fast) ---
a.state_save(slot="checkpoint_1")
a.state_load(slot="checkpoint_1")

# --- Inline mode (blob over socket) ---
r = a.state_save(inline=True)   # r["data"] is bytes (.altstate2)
a.state_load(data=r["data"])

# --- Slot management ---
slots = a.state_list()            # list of dicts (name, size, cycle, pc, ...)
a.state_drop("checkpoint_1")      # remove one
a.state_drop(all=True)            # remove every slot

# --- Idiomatic save/probe/rewind loop ---
with a.checkpoint() as cp:
    a.poke(0x80, 0xff)
    a.frame(60)
    print("after probe: PC =", a.regs()["pc"])
# block exit: rewind to cp, anonymous slot dropped.
```

```c
/* Path mode -- backward-compatible. */
atb_state_save(c, "/tmp/session.altstate2");
atb_state_load(c, "/tmp/session.altstate2");

/* Slot mode -- session-scope in-memory checkpoint. */
atb_state_save_slot(c, "checkpoint_1");
atb_state_load_slot(c, "checkpoint_1");

/* Inline mode -- blob round-trips through the socket. */
unsigned char* blob;
size_t blob_len;
atb_state_save_inline(c, &blob, &blob_len);   /* malloc()'d */
atb_state_load_inline(c, blob, blob_len);
free(blob);

/* Drop one slot (or every slot via NULL). */
atb_state_drop(c, "checkpoint_1");
atb_state_drop(c, NULL);                       /* drop all */
```

### Configuration

```python
# Query all config
cfg = a.config()
# {'ok': True, 'basic': False, 'machine': '800XL', 'memory': '320K', 'debugbrkrun': False}

# Query one key
a.config("machine")           # {'ok': True, 'machine': '800XL'}

# Set a key (returns full config)
a.config("basic", "false")    # no cold reset
a.config("machine", "800")    # triggers cold reset
a.config("memory", "48K")     # triggers cold reset
a.config("debugbrkrun", "true")

# Modern demo/debug hardware
a.config("stereo", "on")          # dual POKEY
a.config("addons", "modern")      # 1088K + Stereo POKEY + VBXE + Covox + SoundBoard + Rapidus
a.device_set("vbxe", True, version=126, base="d700", shared_mem=True)
a.device_set("covox", True, base="d600", size="100", channels=4)
a.device_set("rapidus", True)
print(a.device_get("vbxe"))
```

Supported keys:

| Key           | Values                                                          | Cold reset? |
|---------------|-----------------------------------------------------------------|-------------|
| `basic`       | `true`, `false`, `on`, `off`                                    | no          |
| `machine`     | `800`, `800XL`, `1200XL`, `130XE`, `XEGS`, `1400XL`, `5200`   | yes         |
| `memory`      | `8K`..`1088K`                                                   | yes         |
| `stereo`      | `true`, `false`, `on`, `off`                                    | yes         |
| `stereomono`  | `true`, `false`, `on`, `off`                                    | no          |
| `addons`      | `on`, `off`, `modern`, `stock`                                  | yes; `off`/`stock` leave memory size unchanged |
| `vbxe`, `covox`, `soundboard`, `rapidus`, `slightsid` | `on`, `off`             | yes         |
| `siopatch`    | `on`, `safe`, `off`                                             | no          |
| `burstio`, `accuratedisk`, `casautoboot`, `casautobasicboot` | `on`, `off` | no |
| `artifact`    | `none`, `ntsc`, `ntschi`, `pal`, `palhi`, `auto`, `autohi`      | no          |
| `axlonmemsize`| `none`, `64K`, `128K`, `256K`, `512K`, `1024K`, `2048K`, `4096K`| yes         |
| `highbanks`   | `na`, `0`, `1`, `3`, `15`, `63`, `255`                          | yes         |
| `randmem`, `randdelay` | `on`, `off`                                           | no          |
| `diskemu`     | `generic`, `fastest`, `810`, `1050`, `xf551`, etc.              | no          |
| `debugbrkrun` | `true`, `false`, `on`, `off`                                    | no          |
| `u1mb`        | `true`, `false`, `on`, `off`                                    | yes; forces `1088K` |
| `u1mbrom`     | path, or a registered U1MB firmware's name/id                   | yes; registers the file, makes it the default flash, enables U1MB |

Device commands:

```python
a.device_list()
a.device_get("vbxe")
a.device_add("printer", parent="/", translation_mode="default")
a.device_add("fx80", parent="/printer/parport", auto_lf=True, intl_mode=1)
a.device_set("vbxe", True, version=126, base="d600")
a.device_set("soundboard", True, version=120, base="d2c0")
a.device_remove("rapidus")
a.device_clear()
```

Wire form is token-based: `DEVICE_SET vbxe on version=126 base=d600`.
Quote a complete `key=value` token when a value contains spaces, for example
`DEVICE_SET custom on "path=C:\My Devices\probe.atdevice"`.
`DEVICE_GET` reports `healthy` and a `diagnostics` array for installed
devices. Custom-device descriptor load or compilation failures make
`DEVICE_SET` fail while retaining the device for hot reload; the error response
includes the same device payload and sets `config_loaded` to `false`.

## Rendering

```python
# Inline PNG (works over adb forward, no shared filesystem)
png_bytes = a.screenshot()
open("frame.png", "wb").write(png_bytes)

# Server-side write
a.screenshot(path="/tmp/frame.png")

# Raw XRGB8888 (B,G,R,0 byte order on the wire)
frame = a.rawscreen()
print(frame.width, frame.height, len(frame.pixels))

# For PIL: Image.frombytes("RGBA", (w, h), frame.pixels_rgba())
```

```c
unsigned char* png; size_t len; unsigned int w, h;
atb_screenshot_inline(c, &png, &len, &w, &h);
fwrite(png, 1, len, fp); free(png);

atb_screenshot_path(c, "/tmp/frame.png");

unsigned char* rgba; size_t rlen; unsigned int rw, rh;
atb_rawscreen_inline(c, &rgba, &rlen, &rw, &rh);
free(rgba);
```

## Debugger introspection

```python
# Disassemble at the reset vector
for ins in a.disasm(0xe477, count=8):
    print(ins['addr'], ins['text'])

# Last 32 instructions executed
for h in a.history(32):
    print(f"{h['cycle']:>10}  {h['pc']}  op={h['op']}  a={h['a']}")

# Expression evaluation (lowercase register names)
print(a.eval_expr("dw($fffc)"))         # reset vector value
print(a.eval_expr("a + x * 2"))

# Call stack
for f in a.callstack(8):
    print(f['pc'])

# Memory layout & banking
for region in a.memmap():
    print(region['name'], region['lo'], '-', region['hi'], region['kind'])
print(a.bank_info())
print(a.cart_info())

# Player/missile and POKEY decoded state
print(a.pmg())
print(a.audio_state())
```

```c
atb_disasm(c, 0xe477, 8);
const char* json = atb_last_response(c);  /* parse with your favourite JSON lib */

long val;
atb_eval_expr(c, "dw($fffc)", &val);

atb_callstack(c, 8);
atb_memmap(c);
atb_pmg(c);
atb_audio_state(c);
```

## Breakpoints

```python
bp = a.bp_set(0xe477)
bp_cond = a.bp_set(0x600, condition="x==0")

print(a.bp_list())                          # list every BP

a.bp_clear(bp)
a.bp_clear_all()

# Read watchpoint at RANDOM
ids = a.watch_set(0xd40b, mode="r")

# Read+write watch creates two breakpoints; rolls back on partial failure
ids_rw = a.watch_set(0xd40b, mode="rw")
```

```c
unsigned int bp_id;
atb_bp_set(c, 0xe477, NULL, &bp_id);
atb_bp_set(c, 0x600, "x==0", &bp_id);
atb_bp_clear(c, bp_id);

atb_watch_set(c, 0xd40b, "rw");
```

## Symbols & search

```python
mod_id = a.sym_load("/path/to/game.lab")
addr   = a.sym_resolve("SIOV")              # → $e459
sym    = a.sym_lookup(0xe459)               # {'name':'SIOV','base':'$e459','offset':0}

# Pause to keep the memory view stable across pages.
a.pause()
hits = list(a.iter_memsearch("2059e4", start=0xa000, end=0xc000, limit=64))
```

```c
unsigned int mod, addr;
atb_sym_load(c, "/path/to/game.lab", &mod);
atb_sym_resolve(c, "SIOV", &addr);
atb_sym_lookup(c, 0xe459, "rwx");

unsigned char pat[] = { 0x20, 0x59, 0xe4 };
atb_memsearch(c, pat, sizeof pat, 0xa000, 0xc000);
```

For one page use `a.memsearch_page("2059e4", limit=64)`. Check `has_more`
and resume at `next_start`. In C use `atb_memsearch_page` with an unsigned
cursor output. Zero indicates the final page. Legacy `memsearch` returns
at most 1024 matches.

## Profiler

```python
# Keep the ID to detect a stale connection or replacement recording.

sid = a.profile_start(mode="insns")["session_id"]
try:
    result = a.run_frames_and_wait(300)
finally:
    a.profile_stop(session_id=sid)
report = a.profile_dump(top=20, session_id=sid)
for h in report['hot']:
    print(f"{h['addr']}  cycles={h['cycles']:>8}  calls={h['calls']}")

# Hierarchical call tree
a.profile_start(mode="callgraph")
a.frame(300); a.profile_stop()
for node in a.profile_dump_tree():
    print(node['addr'], 'parent=', node['parent'],
          'incl_cycles=', node['incl_cycles'])
```

```c
atb_profile_start(c, "insns");
atb_frame(c, 300);
atb_profile_stop(c);
atb_profile_dump(c, 20);
```

Each flat row and call-tree node includes these hexadecimal strings:

- `addr`: the legacy low 16 bits of the record address, e.g. `"$a378"`.
- `addr24`: the low 24 bits, e.g. `"$01a378"`. For CPU-space records,
  this is the 65C816 program bank and PC. For global cartridge or PORTB
  extended-memory records, the bank bits identify the mapped memory bank
  instead; they must not be interpreted as the CPU program bank.
- `gaddr`: the full 32-bit profiler record address, e.g. `"$8001a378"`,
  retaining the address-space tag and mapped-bank information. Use this
  field to distinguish records across address spaces.

Call `PROFILE_STOP` before either dump command. Results are cached, so
repeated dumps return the same session; `PROFILE_START` clears that cache.

## Verifier

```python
# Enable StackWrap (0x200) + RecursiveNMI (0x02)
a.verifier_set(0x202)
print(a.verifier_status())                  # {'enabled': True, 'flags': '$202'}
a.verifier_set(0)                           # disable
```

```c
atb_verifier_set(c, 0x202);
atb_verifier_status(c);
atb_verifier_set(c, 0);
```

Verifier violations are reported through Altirra's debugger console
output. v1 of the bridge does **not** expose a structured violation
log; this is a roadmap item awaiting a public log-sink API in
Altirra core.

---

For the wire-level details (exact JSON shapes, error formats,
versioning rules, threat model), see [`PROTOCOL.md`](PROTOCOL.md).
For getting-started, see [`GETTING_STARTED.md`](GETTING_STARTED.md).


### VBXE development

```python
a.device_set("vbxe", True, version=127, base="d600")
a.pause()
s = a.vbxe()                         # actual core, overlay, MEMAC and blitter
base = int(s["register_base"][1:], 16)
a.vbxe_write(0x10000, texture_bytes)   # local RAM; no MEMAC remapping
data = a.vbxe_read(0x10000, 256)
a.vbxe_write(0x4000, bcb_bytes)        # 21-byte blit control block
for offset, value in ((0x50, 0), (0x51, 0x40), (0x52, 0), (0x53, 1)):
    a.hwpoke(base + offset, value)
a.cycles(114 * 3)
print(a.vbxe()["blitter"])
```

`VBXE` provides a structured snapshot, including FX 1.27 FEATURE_CONTROL,
HR+LR overlay mode (`hrlr`), collision latch, submode, and raycast progress.
Use bounded `VBXE_READ addr [length]` / `VBXE_WRITE addr hexbytes` for the
512K local RAM. Requests are 1..16384 bytes and cannot cross $80000. Split
larger uploads into chunks. Queries do not advance emulation or acknowledge
IRQs. Internal blitter fields describe the last processed boundary and are
valid while busy. See [the protocol](PROTOCOL.md#vbxe--vbxe_read--vbxe_write).

C exposes `atb_vbxe`, `atb_vbxe_read`, `atb_vbxe_write`; Pascal exposes `VBXE`,
`VBXERead`, `VBXEWrite`. All use the same ranges and command semantics.
