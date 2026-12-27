# AltirraBridge workflow playbooks

Task-oriented recipes. Pick the one that matches the user's goal,
adapt the script.

All examples use the Python SDK. Translate to C by replacing
`a.method(...)` with `atb_method(c, ...)` per
[`c-quickstart.md`](c-quickstart.md).

---

## Inspect a player update in one call

Use the instruction address from symbols or disassembly. Substitute the
actual RAM addresses for the example X/Y pair. Pick a point after the
update when the goal is to observe its result.

```python
r = a.run_until(120, pc=0x207a, memory=[(0x80, 2)], history=8)
print(r["reason"], r["frames_run"], r["pc"], r.get("breakpoint_id"))
if r["reason"] == "pc":
    print(r["memory"])
    trace = r["history"]
    print(trace["columns"], trace["rows"])
```

A frame limit means the target was not observed within budget. A
breakpoint may have interrupted the run. Resolve it before advancing.
If already at the target, step past it before asking for the next hit.
The memory result describes endpoint changes. To find a transient
writer, set a write watchpoint, run with a frame budget, check the
returned breakpoint ID and clear your own watchpoint in a finally block.

For repeated searches pause once, then process `iter_memsearch` locally.
Keep only hits relevant to the hypothesis. For example, find calls to
a routine and compare their PCs with a compact history of the same range.
Use screenshots only when pixels are part of the question.

## 1. Boot a game and capture the title screen

```python
from altirra_bridge import AltirraBridge

with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex")
    a.frame(180)                       # let the game finish loading
    open("title.png", "wb").write(a.screenshot())
```

`frame(N)` waits server-side until N frames have been emulated, so
your screenshot is taken from a deterministic point in the game's
boot sequence. Adjust `N` per game.

For multi-stage loaders (cassette images, multi-disk software),
allow more frames or query the loader's "ready" condition with
`peek()` / `eval_expr()`.

---

## 2. Walk a game through every level and screenshot each

```python
def screenshot_level(a, level_idx):
    # Game-specific: write the level number into RAM and trigger
    # whatever the game uses to advance. Inspect with the debugger
    # first to find these addresses.
    a.poke(0x80, level_idx)
    a.poke(0x82, 1)                    # "advance" flag
    a.frame(60)                        # let the level draw
    open(f"level_{level_idx:02d}.png", "wb").write(a.screenshot())

with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex")
    a.frame(180)
    for i in range(32):
        screenshot_level(a, i)
```

Pattern: deterministic state injection (`poke`), one-frame settle
(`frame`), inline capture (`screenshot`). Repeat in a tight loop.

---

## 3. AI gameplay agent — frame-step + see + decide

```python
def frame_observation(a):
    """Return everything the agent needs to make a decision."""
    return {
        "frame":  a.rawscreen(),       # RawFrame (XRGB8888)
        "regs":   a.regs(),
        "score":  a.peek(0x88, 2),     # game-specific
        "lives":  a.peek(0x90, 1)[0],
    }

def act(a, action):
    if action == "left":  a.joy(0, "left")
    elif action == "right": a.joy(0, "right")
    elif action == "fire":  a.joy(0, "centre", fire=True)
    else:                   a.joy(0, "centre")

with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex"); a.frame(180)
    while not done(a):
        obs = frame_observation(a)
        act(a, agent.choose(obs))
        a.frame(1)                      # one frame per action
```

Bridge owns its own input slot, so injected joystick state does
NOT fight with real-gamepad input from the host. Disconnect cleanup
releases everything automatically.

---

## 4. Find where a value lives in RAM (search-and-narrow)

```python
def snapshot_ram(a):
    return a.memdump(0x0000, 0x10000)

with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex"); a.frame(180)

    # Capture the snapshot when the value is X
    snap_a = snapshot_ram(a)

    input("change the value in-game then press Enter")
    a.frame(1)
    snap_b = snapshot_ram(a)

    # Find every byte that changed
    candidates = [i for i in range(0x10000) if snap_a[i] != snap_b[i]]
    print(f"{len(candidates)} candidates")
```

This is the cheat-finder workflow. For repeated narrowing, do
multiple snapshots and intersect.

For finding a known byte/word pattern in ROM:

```python
hits = a.memsearch(b"\x4c\x00\x60", start=0xa000, end=0xc000)  # JMP $6000
```

---

## 5. Conditional breakpoint loop — "stop the next time X happens"

```python
with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex"); a.frame(180)

    bp = a.bp_set(0x6000, condition="x==0")
    a.resume()
    # The simulator runs until the breakpoint hits, then halts.
    # Poll for the halt:
    while a.regs()["PC"] != "$6000":
        a.frame(1)
    print("hit:", a.regs())
    a.bp_clear(bp)
```

The condition expression uses Altirra's debugger evaluator
(lowercase register names, `db()` / `dw()` for memory deref,
arithmetic + bitwise ops, symbol lookup). The condition value
cannot contain spaces — wrap complex conditions accordingly.

---

## 6. Watchpoint — "what code touches this address?"

```python
with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex"); a.frame(180)

    # Halt on any read of $80
    a.watch_set(0x80, mode="r")

    a.resume()
    # Wait until the simulator halts at the access...
    while not a.regs()["PC"]:
        a.frame(1)
    # The accessing instruction is at PC. CALLSTACK shows how we
    # got here.
    print("accessed by:", a.regs()["PC"])
    for f in a.callstack(8):
        print("  ", f["pc"])
```

Range watches aren't supported by the underlying API. Set one
`watch_set` per address. `mode="rw"` creates two breakpoints (one
read, one write); `bp_clear` each id from the returned list.

---

## 7. Profile a hot inner loop

```python
with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex"); a.frame(60)

    a.profile_start(mode="insns")
    a.frame(300)                                # collect 5 seconds at 60 fps
    a.profile_stop()

    report = a.profile_dump(top=20)
    print(f"total cycles: {report['total_cycles']}")
    for h in report["hot"]:
        print(f"{h['addr']}  {h['cycles']:>10}  ({h['insns']} insns)")
```

For a hierarchical call tree:

```python
    a.profile_start(mode="callgraph")
    a.frame(300); a.profile_stop()

    nodes = a.profile_dump_tree()
    by_ctx = {n["ctx"]: n for n in nodes}
    for n in sorted(nodes, key=lambda n: -n["incl_cycles"])[:10]:
        depth = 0
        c = n
        while c["parent"] != 0 and depth < 16:
            depth += 1
            c = by_ctx.get(c["parent"], {"parent": 0})
        print(f"{'  '*depth}{n['addr']}  incl={n['incl_cycles']}")
```

**Reminders:**
- Always `profile_stop()` before `profile_dump*()` — the bridge
  rejects dumps on a running profiler.
- Dumps are cached. Use the same session ID to compare several views.
  Restart only when you intend to discard a recording.

---

## 8. Save / load state for deterministic test branches

The bridge supports three save-state destinations -- pick the one
that matches the test's structure.

**In-memory slots** are the workhorse for many-trial loops: no
disk I/O, no temp-file cleanup. Use `bridge.checkpoint()` as a
context manager for save/probe/rewind:

```python
with AltirraBridge.from_token_file(sys.argv[1]) as a:
    a.boot("/path/to/game.xex")
    a.frame(180)

    for trial in range(10):
        with a.checkpoint() as cp:                # save state to anon slot
            run_strategy(a, trial)                # mutate freely
            open(f"trial_{trial}.png", "wb").write(a.screenshot())
        # context exit -> rewound back to the saved state, slot dropped.
```

Or use a named slot if you want to keep it around between blocks:

```python
a.state_save(slot="level_2_start")
for trial in range(10):
    a.state_load(slot="level_2_start")
    run_strategy(a, trial)
```

**File mode** is byte-equivalent to the slot blob; use it for
checkpoints you want to keep across server restarts or share
between machines:

```python
a.state_save("/tmp/checkpoint.altstate2")
a.state_load("/tmp/checkpoint.altstate2")
```

**Inline mode** sends the blob over the socket; pick it when the
client and server don't share a filesystem (Android adb, remote
ssh):

```python
r = a.state_save(inline=True)
# transport r["data"] (bytes) wherever you need it
a.state_load(data=r["data"])
```

All three modes are synchronous -- by the time the call returns,
the save is on disk or the load is applied. The `state_load` family
preserves the simulator's pause state (a paused emulator stays
paused); call `a.resume()` afterwards if you want execution.

`cold_reset()` and `warm_reset()` also preserve pause state -- rely
on this invariant.

---

## 9. Drive the Atari as a custom display device

This pattern can be adapted into a paint program or custom display
driver.

```python
DL_ADDR     = 0x1000
SCREEN_ADDR = 0x2000
ROW_BYTES   = 40   # ANTIC mode D = 160x96, 4 colors, 2 bpp

def build_dlist():
    dl  = bytes([0x70, 0x70, 0x70])                  # 24 blank scanlines
    dl += bytes([0x4D, SCREEN_ADDR & 0xff, SCREEN_ADDR >> 8])  # mode D + LMS
    dl += bytes([0x0D] * 95)                          # 95 more rows
    dl += bytes([0x41, DL_ADDR & 0xff, DL_ADDR >> 8]) # JVB
    return dl

def setup(a):
    a.pause()
    a.memload(DL_ADDR, build_dlist())
    a.memload(SCREEN_ADDR, bytes(40 * 96))            # blank
    a.poke(0x0230, DL_ADDR & 0xff)                    # SDLSTL — OS shadow
    a.poke(0x0231, DL_ADDR >> 8)                      # SDLSTH
    a.poke(0x02C4, 0x0F)                              # COLOR0 = white
    a.poke(0x02C5, 0x46)                              # COLOR1 = red
    a.poke(0x02C6, 0xC8)                              # COLOR2 = green
    a.poke(0x02C8, 0x00)                              # COLBK  = black
    a.resume()

def pack_pixel(buf, x, y, color):
    """Mode D pixel pack: 4 px / byte, 2 bpp MSB-first."""
    off = y * ROW_BYTES + (x >> 2)
    sh  = (3 - (x & 3)) * 2
    buf[off] = (buf[off] & ~(0x03 << sh)) | ((color & 3) << sh)

with AltirraBridge.from_token_file(sys.argv[1]) as a:
    setup(a)
    shadow = bytearray(40 * 96)
    pack_pixel(shadow, 80, 48, 1)                     # one pixel
    a.memload(SCREEN_ADDR, bytes(shadow))
    a.frame(2)
    open("custom.png", "wb").write(a.screenshot())
```

Trick: write the OS display-list shadow registers `$0230/$0231`
instead of ANTIC's `$D402/$D403` directly. The OS VBI re-asserts
shadow→hardware every frame, so this sticks. Ditto for color
register shadows `$02C4-$02C8`.

---

## 10. Headless CI test — boot, screenshot, exit cleanly

```python
import queue, re, subprocess, threading
from altirra_bridge import AltirraBridge

# Spawn the headless server (no GUI window)
proc = subprocess.Popen(
    ["AltirraBridgeServer", "--bridge=tcp:127.0.0.1:0"],
    stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
    stderr=subprocess.PIPE, text=True)

# Keep reading stderr for the whole session, not only until the token
# line: the server keeps logging there, and once the pipe buffer is full
# it blocks (see the note below).
startup = queue.Queue(maxsize=1)
def drain():
    for line in proc.stderr:
        # Only retain the startup token path; discard later diagnostics
        # (or write them to a log file) instead of growing a queue forever.
        if (m := re.search(r"token-file: (.+)", line)):
            try:
                startup.put_nowait(m.group(1).strip())
            except queue.Full:
                pass
threading.Thread(target=drain, daemon=True).start()

a = None
try:
    # The token file includes the listen address. Paths may contain spaces.
    tokf = startup.get(timeout=10)
    a = AltirraBridge.from_token_file(tokf)
    a.boot("/path/to/game.xex"); a.frame(180)
    with open("ci-out.png", "wb") as output:
        output.write(a.screenshot())
finally:
    try:
        if a is not None:
            try:
                a.quit()
            finally:
                a.close()
    finally:
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
```

**Keep draining stderr.** If the server is started with
`stderr=subprocess.PIPE` and the script stops reading after the
token line, the OS pipe buffer (a few KB on Windows) eventually
fills with the server's log lines. The server then blocks on its next
write: `frame()` never returns, or the client gets "connection reset",
and `memdump`, breakpoints or the chip-state commands look like they
crash the server. It is not an emulation crash. Drain stderr in a
thread as above, or redirect it to a file (`stderr=open("bridge.log",
"w")`) and read the token-file line from that file.

Use `AltirraBridgeServer` (not `AltirraSDL --bridge`) for CI: no
window, no fonts, ~30% smaller binary. Same
protocol, same SDK. Linux + macOS + Windows desktop, plus Android
for the bridge built into the AltirraSDL APK.

---

## 11. Reverse engineer a XEX to labelled MADS source

**Goal**: take an unknown `game.xex`, build up labels and
comments, export it as reassemblable MADS source with real
routine labels, inline comments, and `.proc` blocks.

This playbook covers both cases: games that load at their runtime
address (straightforward) and games that self-relocate (need
`reconstructed=True` mode).

```python
from altirra_bridge import AltirraBridge, Project, load_xex
from altirra_bridge.asm_writer import write_all, verify
from altirra_bridge.analyzer import recursive_descent, build_procedures

# 1. Open the XEX and a fresh project
img = load_xex("/path/to/game.xex")
p   = Project.new("game", source_path="../game.xex")  # relative → portable
# A simple code region covering the game's runtime range is often
# enough to seed recursive descent — refine as you discover data.
p.add_region(0xA000, 0xBFFF, "code", label="game_code")

# 2. Boot the emulator and let it settle into attract mode
a = AltirraBridge.from_token_file("/tmp/altirra-bridge-12345.token")
a.boot("/path/to/game.xex")
a.frame(300)
a.pause()

# 3. Declare the game's known entry points as labels (fill in
#    from findings: RUN address, cold start, VBI/DLI vectors,
#    state-machine dispatch, etc.)
p.label(0xA000, "cold_start")
p.label(0xB2A5, "vbi_handler")
p.label(0xB500, "dli_handler")
# ... one label per routine you identify; add comments too:
p.comment(0xA000, "Disable NMI/IRQ, zero HW regs, enter game loop")

# 4. Push labels to Altirra so bridge DISASM output uses them
p.save("/path/to/game.pyA8/project.json")
p.export_lab("/path/to/game.pyA8/_project.lab")
a.sym_load("/path/to/game.pyA8/_project.lab")

# 5a. Byte-exact export (games that load at runtime address)
print(write_all(a, img, p, "/path/to/game.pyA8/exports"))
print(verify(p, "/path/to/game.pyA8/exports"))
# → "VERIFIED: byte-exact match (N bytes)"
```

For **self-relocating** games (very common on Atari 8-bit),
byte-exact mode leaves the real game code labelled only with
synthetic `loc_XXXX:` because the walker sees XEX-file addresses
while project labels live at runtime addresses. Declare the
relocation and switch to reconstructed mode:

```python
# The XEX holds the game code at $4100-$60FF; the relocator at
# $4086 copies it to $A000-$BFFF at boot. Tell the exporter:
p.mark_copy_source(
    xex_start=0x4100,
    xex_end=0x60FF,
    runtime_start=0xA000,
    copy_routine=0x4086,
    runtime_entry=0xA000,
)

# Drop bootstrap code that becomes vestigial once the runtime
# bytes are emitted directly at $A000:
p.exclude_from_reconstructed(0x4080, 0x40FF)  # relocator body
p.exclude_from_reconstructed(0x0400, 0x0419)  # init segment
p.exclude_from_reconstructed(0x02E2, 0x02E3)  # INITAD vector
p.save()

# 5b. Reconstructed export
print(write_all(a, img, p, "/path/to/game.pyA8/exports",
                reconstructed=True))
# → exports now contain seg_00_run_A000.asm with real labels
#    and inline comments on the game code, plus automatic
#    .proc name / .endp blocks around analyzer-safe routines
```

**Assemble + smoke-boot the reconstructed XEX:**

```sh
cd /path/to/game.pyA8/exports && mads main.asm -o:/tmp/game_recon.xex
```

Then boot the reconstructed XEX under the bridge to prove it
actually runs:

```python
a.boot("/tmp/game_recon.xex")
a.frame(300)
open("boot.png", "wb").write(a.screenshot())
```

If the reconstructed XEX doesn't boot, the most common cause is
a missing `exclude_from_reconstructed` — check what the original
INITAD sequence does and exclude the ranges whose targets aren't
loaded anymore.

**Iterate**: re-run `write_all()` every time you add labels,
comments, or region classifications to the project. The ASM
output is **the analysis deliverable**; project.json is the
source of truth that drives it.

---

## Common pitfalls

- **Don't disassemble in Python.** `a.disasm()` already wraps
  Altirra's `ATDisassembleInsn` (symbol resolution, mode auto-pick,
  illegal opcodes). Anything you'd build client-side will be worse.
- **Don't assume `frame(N)` blocks the client.** It returns
  immediately after queuing the gate. The *next* command after it
  blocks server-side until the gate releases. So `frame(60); regs()`
  reads the registers as of the end of the run, not the start.
- **Don't `poke()` into ANTIC/POKEY/GTIA hardware registers
  expecting *no* side effects.** `poke()` is a real CPU bus write:
  it runs the chip's write handler exactly as a `STA $Dxxx` would,
  so poking `PORTB` ($D301) really does switch banks. Altirra's
  memory manager has no side-effect-free write, so there is nothing
  quieter to fall back to — use `hwpoke()` when you *want* a
  hardware register write (it is the same write, in the CPU's
  current bank rather than bank 0), and address the OS shadow
  ($02xx range) when you want the kernel to do it for you.
- **Don't `peek()` `$D40A` (WSYNC) expecting a wait.** Same
  reason — debug reads don't trigger chip side effects.
- **Don't share an `AltirraBridge` across threads.** Use one per
  thread. The server is single-client anyway; multiplex through
  one connection from one thread.
- **Don't leave state stuck on disconnect.** It won't — the bridge
  cleanup releases joystick directions, keys, console switches and
  the input slot when the client disconnects. But knowing this is
  important when debugging "why is my emulator behaving weirdly
  after the test crashed".


## VBXE graphics and FX 1.27 blitter development

Use `device_set("vbxe", True, version=127)` and `vbxe()` to verify the actual
core, register base and feature bits. Core 1.27 has no shared-memory variant;
select 126 explicitly to test that behavior. `vbxe_read(addr, length)` and
`vbxe_write(addr, data)` access all 512K of local RAM without altering MEMAC.
Split transfers into at most 16384 bytes, with no wrap at $80000.

Upload BCBs/textures/XDLs using local writes, drive registers through
`hwpoke(int(vbxe()["register_base"][1:], 16) + offset, value)`, and advance
using `cycles` or `scanlines`. Inspect `vbxe()["blitter"]` for busy, current
BCB/submode, pending containers, collisions and raycast coordinates. `hrlr`
is the HR+LR erroneous overlay mode. Reads never acknowledge IRQs, consume
collision latches, or run the blitter. Internal progress reflects the last
processed emulation boundary; polling without advancing time cannot finish
a blit. Use checkpoints to compare cores or restore a graphics experiment.
