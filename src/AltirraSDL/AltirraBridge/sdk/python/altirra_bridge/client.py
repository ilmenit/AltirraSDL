"""AltirraBridge Python client.

Pure stdlib: socket, json. No external dependencies.

Threading model: not thread-safe. Use one AltirraBridge per thread.
"""

from __future__ import annotations

import base64
import contextlib
import json
import math
import os
import secrets
import socket
import time
from dataclasses import dataclass
from typing import Any, Dict, Iterator, List, Optional, Sequence, Tuple, Union


@dataclass
class RawFrame:
    """A raw GTIA frame capture returned by :meth:`AltirraBridge.rawscreen`.

    Pixel format is XRGB8888 little-endian: each 4-byte group is
    (B, G, R, 0) in memory order. ``stride == width * 4``.
    """

    width: int
    height: int
    stride: int
    pixels: bytes

    def pixels_rgba(self) -> bytes:
        """Return pixels reordered as R, G, B, A (A=255). Suitable
        for ``PIL.Image.frombytes("RGBA", (w, h), data)``.
        """
        out = bytearray(len(self.pixels))
        for i in range(0, len(self.pixels), 4):
            b = self.pixels[i]
            g = self.pixels[i + 1]
            r = self.pixels[i + 2]
            out[i]     = r
            out[i + 1] = g
            out[i + 2] = b
            out[i + 3] = 0xFF
        return bytes(out)


@dataclass
class Checkpoint:
    """A handle to an in-memory save-state slot.

    Yielded by :meth:`AltirraBridge.checkpoint` inside a ``with``
    block. The context manager automatically rewinds the simulator
    to this slot on exit (and drops the slot if it was anonymous).

    Attributes:
        slot:  the slot name (synthetic UUID for anonymous slots)
        info:  the response dict from STATE_SAVE — has keys
               ``size``, ``cycle``, ``pc``, ``machine``, ``memory``,
               ``basic``, plus ``mode`` / ``slot``.
    """
    slot: str
    info: dict
    _bridge: Optional["AltirraBridge"] = None  # set by checkpoint(); private
    _auto_drop: bool = False
    _suppress_rewind: bool = False

    def rewind(self) -> dict:
        """Rewind the simulator to this checkpoint now. Useful when
        you want to rewind mid-block without exiting the ``with``."""
        if self._bridge is None:
            raise BridgeError("Checkpoint not attached to a bridge")
        return self._bridge.state_load(slot=self.slot)

    def keep(self) -> None:
        """Skip the auto-rewind at block exit. Call this when an
        experiment succeeded and you want the simulator to stay in the
        post-experiment state. The slot is still dropped on exit if it
        was anonymous (call :meth:`pin` to keep both)."""
        self._suppress_rewind = True

    def pin(self) -> None:
        """Promote an anonymous checkpoint to a kept slot. After
        ``pin()``, the slot survives block exit; use ``state_drop()``
        to remove it later. The auto-rewind still fires unless you
        also called :meth:`keep`."""
        self._auto_drop = False


class BridgeError(Exception):
    """Base exception for all AltirraBridge client errors."""


class BridgeTimeoutError(BridgeError, TimeoutError):
    """Deadline expired. The connection is closed, no command was replayed."""


class AuthError(BridgeError):
    """The HELLO handshake was rejected (bad or missing token)."""


class RemoteError(BridgeError):
    """The server returned ``{"ok": false, "error": "..."}``.

    The ``error`` attribute holds the server-side error string and
    ``response`` retains the complete structured response.
    """

    def __init__(self, message: str,
            response: Optional[Dict[str, Any]] = None) -> None:
        super().__init__(message)
        self.error = message
        self.response = response if response is not None else {}


def _quote_token(value: Any) -> str:
    """Encode one command token without changing its UTF-8 contents."""
    text = str(value)
    if "\n" in text or "\r" in text:
        raise ValueError("bridge command values cannot contain newlines")
    if text and not any(c.isspace() or c in '\\"\'' for c in text):
        return text
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


class AltirraBridge:
    """Connection to a running AltirraSDL --bridge instance.

    Construct with :meth:`from_token_file` (the common case) or
    :meth:`connect` (when you already know the address and token).

    All command methods raise :class:`BridgeError` (or a subclass) on
    failure. The transport is line-delimited UTF-8: commands sent as
    ``VERB arg1 arg2\\n``, responses read back as a single-line JSON
    object terminated by ``\\n``.

    Use as a context manager to ensure the socket is closed::

        with AltirraBridge.from_token_file("/tmp/altirra-bridge-1234.token") as a:
            a.frame(60)
    """

    # ------------------------------------------------------------------
    # Construction
    # ------------------------------------------------------------------

    def __init__(self, timeout: Optional[float] = 30.0) -> None:
        """Set a wall-clock budget in seconds per request, or None to disable.

        Use a longer timeout for prolonged emulation runs. A timeout does
        not imply the server cancelled the request. Reconnect and verify
        state before issuing further commands.
        """
        self.timeout = timeout
        self._deadline: Optional[float] = None
        self._sock: Optional[socket.socket] = None
        self._recv_buf = bytearray()
        self._authenticated = False

    @property
    def timeout(self) -> Optional[float]:
        return self._timeout

    @timeout.setter
    def timeout(self, seconds: Optional[float]) -> None:
        if seconds is not None and (not math.isfinite(seconds) or seconds <= 0):
            raise ValueError("timeout must be positive and finite or None")
        self._timeout = seconds

    @contextlib.contextmanager
    def _budget(self) -> Iterator[None]:
        # A combined operation (connect + HELLO, FRAME + FRAME_STATUS)
        # shares one absolute deadline across all of its transport calls.
        prev = self._deadline
        if prev is None and self.timeout is not None:
            self._deadline = time.monotonic() + self.timeout
        try:
            yield
        except (RemoteError, BridgeTimeoutError):
            raise
        except socket.timeout as e:
            self.close()
            raise BridgeTimeoutError(
                "Bridge timed out and disconnected. Check state before retrying."
            ) from e
        except OSError as e:
            self.close()
            raise BridgeError(f"Bridge transport failed: {e}") from e
        except BaseException:
            self.close()
            raise
        finally:
            self._deadline = prev

    def _remaining(self) -> Optional[float]:
        if self._deadline is None:
            return None
        left = self._deadline - time.monotonic()
        if left <= 0:
            raise socket.timeout()
        return left

    @classmethod
    def from_token_file(cls, path: str, timeout: Optional[float] = 30.0) -> "AltirraBridge":
        """Read a token file written by AltirraSDL on startup, connect
        to the address it names, perform the HELLO handshake, and
        return a ready-to-use bridge instance.

        The token file is logged to stderr by AltirraSDL when launched
        with ``--bridge``::

            [bridge] listening on tcp:127.0.0.1:54321
            [bridge] token-file: /tmp/altirra-bridge-12345.token

        It contains the bound address on the first line and the
        128-bit hex session token on the second.
        """
        if not os.path.exists(path):
            raise BridgeError(f"token file not found: {path}")
        with open(path, "r", encoding="utf-8") as f:
            lines = [ln.rstrip("\r\n") for ln in f.readlines()]
        if len(lines) < 2:
            raise BridgeError(f"token file is malformed: {path}")
        addr, token = lines[0], lines[1]
        b = cls(timeout=timeout)
        with b._budget():
            b.connect(addr)
            b.hello(token)
        return b

    # ------------------------------------------------------------------
    # Lifecycle
    # ------------------------------------------------------------------

    def connect(self, addr_spec: str) -> None:
        """Open the socket. Does not perform HELLO; call :meth:`hello`
        next or use :meth:`from_token_file` for the combined call.

        ``addr_spec`` accepts the same forms as the server's
        ``--bridge`` argument:

        * ``tcp:127.0.0.1:54321`` — loopback TCP (all platforms)
        * ``unix:/path/to/sock`` — POSIX filesystem UDS (POSIX only)
        """
        self.close()
        if addr_spec.startswith("tcp:"):
            rest = addr_spec[4:]
            host, _, port_str = rest.rpartition(":")
            if not host or not port_str:
                raise BridgeError(f"bad tcp spec: {addr_spec}")
            port = int(port_str)
            with self._budget():
                self._sock = s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.settimeout(self._remaining())
                s.connect((host, port))
            # Disable Nagle on the client side. The server already
            # sets TCP_NODELAY on accept, but the option is
            # per-direction — without this, small client writes get
            # batched by the kernel and interact with delayed-ACK
            # to add up to ~40 ms stalls on every request/response
            # round-trip on localhost.
            try:
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except OSError:
                pass  # non-fatal; connection still works, just slower
        elif addr_spec.startswith("unix:"):
            path = addr_spec[5:]
            with self._budget():
                self._sock = s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.settimeout(self._remaining())
                s.connect(path)
        else:
            raise BridgeError(f"unsupported addr spec: {addr_spec}")

    def hello(self, token: str) -> dict:
        """Authenticate. Returns the server's HELLO response payload
        (a dict with at least ``protocol``, ``server``, ``paused``).

        Raises :class:`AuthError` if the token is wrong.
        """
        resp = self._send_command(f"HELLO {token}")
        if not resp.get("ok"):
            raise AuthError(resp.get("error", "HELLO rejected"))
        self._authenticated = True
        return resp

    def close(self) -> None:
        """Close the socket. Idempotent."""
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self._recv_buf.clear()
        self._authenticated = False

    def __enter__(self) -> "AltirraBridge":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    # ------------------------------------------------------------------
    # Phase 1 commands
    # ------------------------------------------------------------------

    def ping(self) -> dict:
        """Round-trip liveness check. Returns the parsed response."""
        return self._cmd_ok("PING")

    def pause(self) -> dict:
        """Pause the simulator after any active gate releases."""
        return self._cmd_ok("PAUSE")

    def resume(self) -> dict:
        """Resume free-running emulation after any active step gate."""
        return self._cmd_ok("RESUME")

    def frame(self, n: int = 1) -> dict:
        """Run ``n`` frames then re-pause. Returns immediately; the
        next command waits server-side until the gate releases.

        ``n`` must be ``>= 1`` and reasonable (the server caps it at
        one million to catch obvious bugs).
        """
        return self._cmd_ok(self._frame_command(n))

    @staticmethod
    def _frame_command(n: int) -> str:
        if not isinstance(n, int) or n < 1:
            raise BridgeError("frame count must be an integer >= 1")
        return f"FRAME {n}"

    def frame_status(self) -> dict:
        """Wait for the last FRAME or RUN_UNTIL and report its stop reason."""
        return self._cmd_ok("FRAME_STATUS")

    def run_frames_and_wait(self, n: int = 1) -> dict:
        """Run up to n frames. Inspect frames_run, stopped_early and reason."""
        command = self._frame_command(n)
        with self._budget():
            self._cmd_ok(command)
            return self.frame_status()

    def run_until(self, frames: int, *, pc: Optional[int] = None,
                  memory: Optional[Sequence[Tuple[int, int]]] = None,
                  changed_only: bool = True, history: int = 0,
                  cpu: bool = True) -> dict:
        """Run until PC, breakpoint, pause or frame limit and sample state.

        Pass memory as (address, byte_count) pairs, up to 4096 bytes total.
        The returned reason distinguishes the target PC from the frame limit.
        """
        cmd = f"RUN_UNTIL frames={frames:d}"
        if pc is not None:
            cmd += f" pc=${pc:x}"
        if memory:
            cmd += " memory=" + ",".join(
                f"${addr:x}:{length:d}" for addr, length in memory)
        cmd += f" changed_only={int(changed_only)} history={history:d} cpu={int(cpu)}"
        return self._cmd_ok(cmd)

    def cycles(self, n: int = 1) -> dict:
        """Run n emulated machine cycles and pause. The next command is
        a completion barrier; clock() reports whether a breakpoint ended
        the step early. Includes DMA/WSYNC time, not CPU instruction count.
        """
        if type(n) is not int or not 1 <= n <= 100_000_000:
            raise BridgeError("cycle count must be between 1 and 100000000")
        return self._cmd_ok(f"CYCLES {n}")

    def scanlines(self, n: int = 1) -> dict:
        """Run n scanline durations (114 machine cycles each), then pause.
        Retains the current horizontal beam position; does not align to
        the start of a scanline. The next command waits for completion.
        """
        if type(n) is not int or not 1 <= n <= 100_000_000 // 114:
            raise BridgeError("scanline count must be between 1 and 877192")
        return self._cmd_ok(f"SCANLINES {n}")

    def clock(self) -> dict:
        """64-bit emulated tick and last cycle/scanline step result."""
        return self._cmd_ok("CLOCK")

    def warp(self, enabled: Optional[bool] = None) -> dict:
        """Read or set warp speed (System > Warp Speed).

        With ``enabled=None`` only reads. Returns ``warp`` (the toggle)
        and ``active`` (warp in effect, including a held warp key).
        """
        if enabled is None:
            return self._cmd_ok("WARP")
        return self._cmd_ok("WARP on" if enabled else "WARP off")

    def pokey_trace_start(self, capacity: int = 65536) -> dict:
        """Start/restart a bus-write trace. Returns initial register
        snapshots for all enabled chips. Require valid=True on each read;
        overflow or resets/state replacement invalidate the stream.
        """
        if type(capacity) is not int or not 1 <= capacity <= 1_000_000:
            raise BridgeError("trace capacity must be between 1 and 1000000")
        return self._cmd_ok(f"POKEY_TRACE start {capacity}")

    def pokey_trace_read(self, max_events: int = 4096) -> dict:
        """Drain ordered {tick, chip, reg, value} events, preserving
        repeated writes. tick is absolute emulated machine-cycle time.
        """
        if type(max_events) is not int or not 1 <= max_events <= 4096:
            raise BridgeError("trace read count must be between 1 and 4096")
        return self._cmd_ok(f"POKEY_TRACE read {max_events}")

    def pokey_trace_stop(self) -> dict:
        """Stop capture; queued events remain available to read."""
        return self._cmd_ok("POKEY_TRACE stop")

    def pokey_trace_status(self) -> dict:
        """Report recording, validity, queue/capacity, tick and dropped count."""
        return self._cmd_ok("POKEY_TRACE status")

    def quit(self) -> dict:
        """Ask the AltirraSDL process to exit cleanly. The socket
        will close shortly afterwards.
        """
        return self._cmd_ok("QUIT")

    # ------------------------------------------------------------------
    # Phase 2 commands — state read
    # ------------------------------------------------------------------

    def regs(self) -> dict:
        """CPU registers + status flags + cycle counter + CPU mode.

        Fields: ``PC, A, X, Y, S, P`` (all hex strings like ``"$3c"``),
        ``flags`` (8-char string like ``"N--B-IZC"``), ``cycles``
        (integer cycle counter since reset), ``mode``
        (``"6502"`` / ``"65C02"`` / ``"65C816"``).

        On a 65C816 the reply also carries ``K`` (program bank),
        ``B`` (data bank), ``D`` (direct page), ``SH`` (high byte of
        the stack pointer), ``AH``/``XH``/``YH`` (high bytes of the
        16-bit registers) and ``E`` (1 in emulation mode, 0 in
        native mode).
        """
        return self._cmd_ok("REGS")

    def peek(self, addr: int, length: int = 1) -> bytes:
        """Read ``length`` bytes from memory starting at ``addr``.

        Returns a ``bytes`` object. Uses the debug-safe read path —
        reading I/O register addresses ($D000-$D7FF) does NOT trigger
        ANTIC/GTIA/POKEY side effects.

        ``length`` is capped server-side at 16384.
        """
        resp = self._cmd_ok(f"PEEK ${addr:x} {length}")
        return bytes.fromhex(resp["data"])

    def peek16(self, addr: int) -> int:
        """Read a little-endian 16-bit word from ``addr``.

        Convenience wrapper around two PEEK bytes; saves one round
        trip. Returns an int.
        """
        resp = self._cmd_ok(f"PEEK16 ${addr:x}")
        return int(resp["value"].lstrip("$"), 16)

    def antic(self) -> dict:
        """ANTIC register state plus beam position and current DLIST."""
        return self._cmd_ok("ANTIC")

    def gtia(self) -> dict:
        """GTIA register state — all 32 registers with descriptive
        field names (HPOSP0..3, COLPF0..3, PRIOR, GRACTL, etc.) plus
        the current console-switch input state.
        """
        return self._cmd_ok("GTIA")

    def pokey(self, chip: int = 1) -> dict:
        """POKEY register state — AUDF/AUDC for all four channels,
        AUDCTL, IRQEN, SKCTL, and the other write-side registers.

        ``chip`` selects the chip on a dual-POKEY (stereo) machine:
        ``1`` (default) is the primary POKEY, ``2`` the stereo slave.
        Asking for chip 2 without ``config("stereo", "true")`` is an
        error.
        """
        if chip == 1:
            return self._cmd_ok("POKEY")
        return self._cmd_ok(f"POKEY {chip}")

    def vbxe(self) -> dict:
        """VBXE configuration, overlay, MEMAC and blitter snapshot.

        Returns ``present=False`` when absent. Blitter internals describe
        the last processed scanline; this read does not advance emulation.
        """
        return self._cmd_ok("VBXE")

    def vbxe_read(self, addr: int, length: int = 1) -> bytes:
        """Read 1..16384 bytes of local VBXE RAM, bypassing CPU MEMAC."""
        if not 0 <= addr < 0x80000 or not 1 <= length <= 16384 or addr + length > 0x80000:
            raise ValueError("VBXE range must fit in 512K RAM (1..16384 bytes)")
        return bytes.fromhex(self._cmd_ok(f"VBXE_READ ${addr:x} {length}")["data"])

    def vbxe_write(self, addr: int, data: bytes) -> dict:
        """Write local VBXE RAM without changing MEMAC or starting a blit.

        Use :meth:`hwpoke` at the returned ``register_base`` to configure
        registers and start a blit; :meth:`cycles` advances its execution.
        """
        data = bytes(data)
        if not 0 <= addr < 0x80000 or not 1 <= len(data) <= 16384 or addr + len(data) > 0x80000:
            raise ValueError("VBXE range must fit in 512K RAM (1..16384 bytes)")
        return self._cmd_ok(f"VBXE_WRITE ${addr:x} {data.hex()}")

    def pia(self) -> dict:
        """PIA register state — PORTA/B, DDRA/B, CRA/B, plus the
        currently driven port outputs (with DDR applied).
        """
        return self._cmd_ok("PIA")

    def dlist(self) -> list:
        """Walk the current ANTIC display list and return a list of
        decoded entries. Each entry is a dict with: ``addr``, ``ctl``,
        ``mode``, ``kind`` (``graphics``/``blank``/``jmp``/``jvb``),
        ``lms``, ``dli``, ``hscrol``, ``vscrol``, ``pf``, ``dmactl``,
        ``chbase``.
        """
        resp = self._cmd_ok("DLIST")
        return resp.get("entries", [])

    def hwstate(self) -> dict:
        """Combined snapshot: CPU + ANTIC + GTIA + POKEY + PIA in one
        round trip. Returns a dict with sub-objects for each of the
        five sections.
        """
        return self._cmd_ok("HWSTATE")

    def palette(self) -> bytes:
        """GTIA analysis palette — 256 RGB24 entries (768 bytes) as
        a flat ``bytes`` object. Use ``palette[i*3:i*3+3]`` for the
        RGB triple of color index ``i``.
        """
        resp = self._cmd_ok("PALETTE")
        return bytes.fromhex(resp["data"])

    def load_act_palette(self, act_bytes: bytes) -> float:
        """Upload a 768-byte Adobe Color Table (``.act``) and run
        the palette-fitting solver that Windows Altirra uses in its
        Color Image Reference dialog. Two passes: matching=None,
        then matching=sRGB. The server updates the active profile's
        NTSC (or PAL, if currently in PAL mode) analog-decoder
        parameters so GTIA composites subsequent frames with a
        palette that approximates the supplied .act.

        Returns the achieved per-channel standard-error of the fit
        (roughly "how close the analog model got to the target",
        same metric the Windows dialog reports).

        Takes roughly 50-200 ms wall-clock depending on CPU and
        complexity of the target palette. Safe to call at any
        time; persists until the next :meth:`reset_palette` or
        :meth:`cold_reset`.
        """
        if len(act_bytes) != 768:
            raise BridgeError(
                f"load_act_palette: expected 768 bytes, got {len(act_bytes)}")
        import base64
        b64 = base64.b64encode(act_bytes).decode("ascii")
        resp = self._cmd_ok(f"PALETTE_LOAD_ACT {b64}")
        return float(resp.get("rms_error", 0.0))

    def reset_palette(self) -> dict:
        """Restore GTIA's factory-default NTSC and PAL color
        parameters, undoing any prior :meth:`load_act_palette`.
        """
        return self._cmd_ok("PALETTE_RESET")

    def screen_text(self) -> list:
        """Decode every currently-displayed ANTIC text-mode row
        (modes 2/3/6/7) to text, top to bottom. Returns a list of
        strings, one per row, leading/trailing spaces trimmed; blank
        or graphics-mode rows are omitted, so a title screen with no
        active text mode returns ``[]``.

        Reads via ANTIC's own DMA memory view, so it stays correct
        even when the playfield address is banked or ROM-shadowed —
        the same decode logic backing the GUI's mouse click-drag
        text selection / copy feature.
        """
        resp = self._cmd_ok("SCREEN_TEXT")
        return resp.get("lines", [])

    # ------------------------------------------------------------------
    # Phase 3 commands — state write & input injection
    # ------------------------------------------------------------------

    def poke(self, addr: int, value: int) -> dict:
        """Write a byte at ``addr`` (0..$FFFF), in bank 0.

        This is a real CPU bus write with the CPU's view of memory
        applied (PORTB banking, cartridge mapping, OS ROM overlay).
        It is **not** side-effect free: writing an I/O page
        ($D000-$D7FF) runs the chip's write handler exactly as a
        ``STA $Dxxx`` would. Altirra's memory manager has no
        side-effect-free write, so there is nothing quieter to use.
        """
        return self._cmd_ok(f"POKE ${addr:x} ${value & 0xFF:02x}")

    def poke16(self, addr: int, value: int) -> dict:
        """Write a little-endian 16-bit word at ``addr``. Same write
        path and the same I/O side effects as :meth:`poke`."""
        return self._cmd_ok(f"POKE16 ${addr:x} ${value & 0xFFFF:04x}")

    def hwpoke(self, addr: int, value: int) -> dict:
        """Hardware-register poke: the same kind of CPU bus write as
        :meth:`poke`, differing only in the bank it targets —
        :meth:`poke` forces bank 0, ``hwpoke`` uses the bank the CPU
        is currently executing in. On a 6502 or 65C02 the two are
        equivalent.

        Either one drives ANTIC's ``DLISTL``/``DLISTH``/``DMACTL``,
        GTIA's colour registers, POKEY audio registers, etc. from
        a bare-metal client that has parked the CPU via
        :meth:`boot_bare`.
        """
        return self._cmd_ok(f"HWPOKE ${addr:x} ${value & 0xFF:02x}")

    def memload(self, addr: int, data: bytes) -> dict:
        """Load arbitrary bytes into RAM starting at ``addr``. Sent
        inline as base64; works over `adb forward` on Android with
        no shared filesystem.
        """
        import base64
        b64 = base64.b64encode(data).decode("ascii")
        return self._cmd_ok(f"MEMLOAD ${addr:x} {b64}")

    def memdump(self, addr: int, length: int) -> bytes:
        """Read ``length`` bytes (max 65536) from ``addr`` and return
        them. Same debug-safe read path as :meth:`peek`, just with
        a larger cap and a base64-encoded wire payload.
        """
        import base64
        resp = self._cmd_ok(f"MEMDUMP ${addr:x} {length}")
        return base64.b64decode(resp["data"])

    def joy(self, port: int, direction: str = "centre",
            fire: bool = False) -> dict:
        """Inject joystick state for ``port`` (0..3).

        ``direction`` is one of: ``centre``, ``up``, ``down``,
        ``left``, ``right``, ``upleft``, ``upright``, ``downleft``,
        ``downright`` (compass forms ``n``, ``ne``, ``e``, ``se``,
        ``s``, ``sw``, ``w``, ``nw``, ``c`` are also accepted).
        """
        cmd = f"JOY {port} {direction}"
        if fire:
            cmd += " fire"
        return self._cmd_ok(cmd)

    def key(self, name: str, shift: bool = False, ctrl: bool = False) -> dict:
        """Push one keystroke into POKEY's queue.

        ``name`` is a key identifier like ``"A"``, ``"SPACE"``,
        ``"RETURN"``, ``"ESC"``, ``"1"`` etc. The full table lives
        in the server's ``bridge_commands_write.cpp``. Letters are
        case-insensitive (the lowercase letter is the on-key).

        ``shift``/``ctrl`` OR the corresponding KBCODE bits.
        """
        cmd = f"KEY {name}"
        if shift: cmd += " shift"
        if ctrl:  cmd += " ctrl"
        return self._cmd_ok(cmd)

    def type(self, text: str) -> dict:
        """Push one keystroke per character of ``text`` into POKEY's
        queue in a single round trip.

        Unlike :meth:`key`, this covers full punctuation (``!@#$%^&*
        ()"':`` etc.) via the same character table Windows Altirra's
        "paste text as keystrokes" feature uses — no need to look up
        Atari's keyboard shift layout yourself.

        Returns ``{"ok": True, "typed": N, "skipped": [...]}`` —
        ``skipped`` lists any characters with no key mapping (e.g.
        emoji) so the caller can see what didn't get typed, rather
        than just a shorter string on screen than expected.

        ``text`` must not contain a newline — the wire protocol is
        line-delimited, so an embedded ``\\n`` would corrupt framing.
        """
        if "\n" in text or "\r" in text:
            raise BridgeError("type: text must not contain a newline")
        return self._cmd_ok("TYPE " + _quote_token(text))

    def key_raw(self, name: str, down: bool = True,
                shift: bool = False, ctrl: bool = False) -> dict:
        """Hold a key down in POKEY's key matrix (``down=True``) or
        release it, the way the physical keyboard does.

        ``key()`` goes through the cooked queue, which waits for the
        keyboard IRQ to be enabled and acknowledged; a program that
        polls SKSTAT/KBCODE with the IRQ off (a firmware setup screen)
        never sees it. The matrix path drives the scan emulation
        instead, and the key stays down until released. ``shift`` and
        ``ctrl`` hold or release the modifier keys alongside.
        ``key_raw("all", down=False)`` releases every key and modifier.
        """
        cmd = f"KEYRAW {name} " + ("down" if down else "up")
        if shift: cmd += " shift"
        if ctrl:  cmd += " ctrl"
        return self._cmd_ok(cmd)

    def consol(self, start: bool = False, select: bool = False,
               option: bool = False) -> dict:
        """Hold the named console switches down (active-low). Any
        switches not passed True are released. Pass no arguments to
        release all three switches.
        """
        names = []
        if start:  names.append("start")
        if select: names.append("select")
        if option: names.append("option")
        return self._cmd_ok("CONSOL " + " ".join(names) if names else "CONSOL")

    def boot(self, path: str) -> dict:
        """Load and boot a media file (XEX/ATR/CAS/CAR). The action
        is queued via the SDL3 deferred-action queue and runs at
        the start of the next frame.

        After ``boot()``, issue ``frame(N)`` to wait for the load
        to complete before reading state.
        """
        return self._cmd_ok(f"BOOT {path}")

    def boot_bare(self) -> dict:
        """Boot a tiny embedded stub that parks the CPU and leaves
        the machine as a blank raw-display canvas.

        The server ships a 30-byte stub XEX. When loaded, it:

        - disables IRQs and NMIs (no VBI, no DLI, no reset NMI)
        - disables ANTIC DMA (screen blank)
        - unmaps the BASIC cartridge
        - parks the CPU in an infinite ``JMP *`` loop

        After ``boot_bare()`` returns, the stub is **guaranteed**
        to have fully loaded and be executing its park loop: the
        server polls for the stub signature at ``$0600`` and a CPU
        PC inside the park region before it sends the response.
        No frame-settle handshake is required on the client side.

        After this call the client owns the machine. It can POKE
        ANTIC's ``DLISTL``/``DLISTH`` (``$D402``/``$D403``) via
        :meth:`hwpoke`, install a display list anywhere in RAM,
        enable DMACTL, write pixel data, and never have the OS
        modify any of it. This is the recommended pattern for any
        client that wants to use the emulator as a raw display
        device — see the 04_paint example.

        Typical wall-clock latency: 1-3 seconds (bounded by OS
        cold-boot time on NTSC, which the server advances through
        internally).

        See also: :meth:`load_act_palette`, :meth:`reset_palette`.
        """
        return self._cmd_ok("BOOT_BARE")

    def mount(self, drive: int, path: str, mode: Optional[str] = None) -> dict:
        """Mount a disk image into ``drive`` (0..14, where 0=D1).

        ``mode`` overrides the write mode this mount uses instead of
        falling back to the drive's existing write mode (if already
        attached) or the global default write mode. One of ``"ro"``
        (read-only), ``"rw"`` (Real R/W -- writes flush straight back to
        the image file), ``"vrw"`` (Virtual R/W -- writes stay in
        memory), or ``"vrwsafe"`` (Virtual R/W, no format support).
        Omit it to keep the existing default-resolution behaviour.
        Named to match the wire protocol's ``mode=`` argument, so macro
        steps can pass it straight through as ``{"mount": {"drive": 0,
        "path": "...", "mode": "rw"}}``.
        """
        cmd = f"MOUNT {drive} {path}"
        if mode is not None:
            lower_mode = mode.lower()
            if lower_mode not in ("ro", "rw", "vrw", "vrwsafe"):
                raise BridgeError(
                    f"mount: mode must be one of ro, rw, vrw, vrwsafe (got {mode!r})")
            cmd += f" mode={lower_mode}"
        return self._cmd_ok(cmd)

    def eject(self, drive: Optional[int] = None, all: bool = False) -> dict:
        """Unmount the disk in ``drive`` (0..14). Pass ``all=True``
        instead of ``drive`` to eject every drive at once.
        """
        if all:
            if drive is not None:
                raise BridgeError("eject: pass at most one of drive= / all=")
            return self._cmd_ok("EJECT all=true")
        return self._cmd_ok(f"EJECT drive={drive if drive is not None else 0}")

    def cart_eject(self, slot: Optional[int] = None) -> dict:
        """Remove the cartridge. Pass ``slot`` (0=primary, 1=secondary)
        to eject just one slot; omit it to eject both. Cold-resets the
        machine so the bus map reflects the change.
        """
        return self._cmd_ok("CART_EJECT" if slot is None else f"CART_EJECT slot={slot}")

    def fresh(self, keep: Optional[str] = None) -> dict:
        """One-shot "factory reset": clears every piece of
        session-scope bridge state (breakpoints, watches, loaded
        symbols, profiler, verifier, mounted media) and cold-resets.

        ``keep`` is a comma-separated subset of ``bps``, ``symbols``,
        ``profile``, ``verifier``, ``media``, ``reset`` (skip the
        trailing cold reset) to preserve instead of clearing.
        Intended for AI-agent loops doing many iterations, to prevent
        state drift across runs.
        """
        return self._cmd_ok("FRESH" if keep is None else f"FRESH keep={keep}")

    def cold_reset(self) -> dict:
        """Cold-reset the simulator. Preserves pause state."""
        return self._cmd_ok("COLD_RESET")

    def warm_reset(self) -> dict:
        """Warm-reset the simulator (Reset key). Preserves pause state."""
        return self._cmd_ok("WARM_RESET")

    # ------------------------------------------------------------------
    # Save states.
    #
    # Three modes, exactly one per call:
    #
    #   state_save(path)              -> .altstate2 file on the server
    #   state_save(slot="name")       -> in-memory slot, session-scope
    #   state_save(inline=True)       -> raw blob bytes in result["data"]
    #
    #   state_load(path)              <- .altstate2 file
    #   state_load(slot="name")       <- in-memory slot
    #   state_load(data=blob_bytes)   <- inline blob (bytes)
    #
    # All three modes are synchronous: by the time the call returns,
    # the snapshot has been written or applied. No frame(1) gating
    # needed.
    #
    # Pause state is preserved across STATE_LOAD (paused stays
    # paused, running stays running). The captured snapshot's
    # running flag is intentionally not honoured -- call
    # :meth:`pause` or :meth:`resume` explicitly after the load if
    # you need a particular state.
    # ------------------------------------------------------------------

    def state_save(
        self,
        path: Optional[str] = None,
        *,
        slot: Optional[str] = None,
        inline: bool = False,
    ) -> dict:
        """Save the simulator snapshot. Specify exactly one destination.

        Args:
            path:    server-side file path (use the backward-compatible
                     positional form). The serialized format is the
                     same .altstate2 that AltirraSDL's File > Save State
                     menu writes.
            slot:    in-memory slot name. Session-scope -- slots are
                     dropped when the server exits or on
                     :meth:`state_drop`. Free of disk I/O.
            inline:  if True, return the raw blob in ``result["data"]``
                     (bytes, already base64-decoded). Useful when the
                     client and server don't share a filesystem
                     (Android adb forward, remote ssh).

        Returns:
            A dict with the response fields plus, for inline mode,
            ``data`` containing the raw bytes (already decoded). Keys
            include ``mode``, ``size``, ``cycle``, ``pc``, ``machine``,
            ``memory``, ``basic``.
        """
        modes = int(path is not None) + int(slot is not None) + int(inline)
        if modes != 1:
            raise BridgeError(
                "state_save: specify exactly one of path, slot=, inline=True"
            )
        if path is not None:
            r = self._cmd_ok(f"STATE_SAVE {path}")
        elif slot is not None:
            r = self._cmd_ok(f"STATE_SAVE slot={slot}")
        else:
            r = self._cmd_ok("STATE_SAVE inline=true")
            # Decode base64 for the caller so r["data"] is bytes.
            if "data" in r and isinstance(r["data"], str):
                r["data"] = base64.b64decode(r["data"])
        return r

    def state_load(
        self,
        path: Optional[str] = None,
        *,
        slot: Optional[str] = None,
        data: Optional[bytes] = None,
    ) -> dict:
        """Load a previously-saved snapshot. Specify exactly one source.

        Args:
            path:  server-side file path.
            slot:  in-memory slot name (see :meth:`state_save`).
            data:  raw .altstate2 bytes (e.g. the ``data`` field from
                   a previous ``state_save(inline=True)``).

        Returns:
            A dict with the response fields. Pause state is preserved
            -- call :meth:`resume` after if you want execution.
        """
        modes = int(path is not None) + int(slot is not None) + int(data is not None)
        if modes != 1:
            raise BridgeError(
                "state_load: specify exactly one of path, slot=, data="
            )
        if path is not None:
            return self._cmd_ok(f"STATE_LOAD {path}")
        if slot is not None:
            return self._cmd_ok(f"STATE_LOAD slot={slot}")
        # Inline data — base64-encode in transit.
        b64 = base64.b64encode(data).decode("ascii")
        return self._cmd_ok(f"STATE_LOAD data={b64}")

    def state_list(self) -> List[dict]:
        """Enumerate the in-memory slot store. Returns a list of dicts
        each with ``name``, ``size``, ``cycle``, ``pc``, ``machine``,
        ``memory``, ``basic`` -- sorted by name."""
        r = self._cmd_ok("STATE_LIST")
        return r.get("slots", [])

    def state_drop(
        self,
        name: Optional[str] = None,
        *,
        all: bool = False,
    ) -> int:
        """Drop one slot, or every slot.

        Args:
            name:  the slot to drop (passed positionally or as the
                   first keyword). Mutually exclusive with ``all``.
            all:   if True, drop every slot.

        Returns:
            The number of slots that were removed.
        """
        if all and name is not None:
            raise BridgeError("state_drop: pass name OR all=True, not both")
        if all:
            r = self._cmd_ok("STATE_DROP all=true")
        elif name is not None:
            # Use the explicit slot= form so slot names containing
            # '=' don't get reinterpreted by the server's key=value
            # parser.
            r = self._cmd_ok(f"STATE_DROP slot={name}")
        else:
            raise BridgeError("state_drop: pass a slot name, or all=True")
        return int(r.get("dropped", 0))

    @contextlib.contextmanager
    def checkpoint(self, name: Optional[str] = None) -> Iterator[Checkpoint]:
        """Save state, yield a :class:`Checkpoint`, auto-rewind on exit.

        The canonical "save / probe / rewind" loop for analysis::

            with bridge.checkpoint() as cp:
                bridge.poke(0x80, 0xFF)     # poke something interesting
                bridge.frame(60)
                print("PC =", bridge.regs()["pc"])
            # block exits -> simulator is back at the saved state,
            # the anonymous slot has been dropped.

        Named checkpoints persist after the block. They still auto-
        rewind on exit (use ``cp.keep()`` to suppress) but are NOT
        auto-dropped, so you can reload them later::

            with bridge.checkpoint("level_2") as cp:
                ... # block does its thing
            # rewound back to level_2 start, slot 'level_2' still in store.
            bridge.state_load(slot="level_2")  # rewind again later.

        Nested checkpoints are fine; each yields its own slot.

        Raises:
            BridgeError: if the save fails.
        """
        auto_drop = (name is None)
        slot_name = name if name is not None else f"_cp_{secrets.token_hex(6)}"
        info = self.state_save(slot=slot_name)
        cp = Checkpoint(
            slot=slot_name,
            info=info,
            _bridge=self,
            _auto_drop=auto_drop,
            _suppress_rewind=False,
        )
        try:
            yield cp
        finally:
            if not cp._suppress_rewind:
                try:
                    self.state_load(slot=cp.slot)
                except BridgeError:
                    # If the slot got dropped externally we don't
                    # want to mask the user's own exception. The
                    # rewind is best-effort.
                    pass
            if cp._auto_drop:
                try:
                    self.state_drop(cp.slot)
                except BridgeError:
                    pass

    def config(self, key: Optional[str] = None,
               value: Optional[str] = None) -> dict:
        """Query or set simulator configuration.

        * ``config()`` — return all config keys.
        * ``config("basic")`` — query one key.
        * ``config("basic", "false")`` — set a key, return full config.

        Supported keys:

        * ``basic`` — ``"true"``/``"false"``: built-in BASIC enabled.
        * ``machine`` — hardware mode: ``"800"``, ``"800XL"``,
          ``"130XE"``, ``"XEGS"``, ``"1200XL"``, ``"1400XL"``,
          ``"5200"``.
        * ``memory`` — RAM size: ``"8K"`` through ``"1088K"``.
        * ``stereo`` / ``stereomono`` — dual POKEY and mono downmix.
        * ``addons`` — ``"modern"`` enables 1088K, Stereo POKEY,
          VBXE, Covox, SoundBoard, and Rapidus; ``"stock"`` disables
          the add-on device set.
        * ``vbxe``, ``covox``, ``soundboard``, ``rapidus``,
          ``slightsid`` — quick device aliases.
        * ``siopatch``, ``burstio``, ``accuratedisk``,
          ``casautoboot``, ``casautobasicboot`` — SIO/disk/cassette
          command-line parity toggles.
        * ``artifact``, ``axlonmemsize``, ``highbanks``, ``randmem``,
          ``randdelay``, ``diskemu`` — video, memory, loader, and disk
          emulation options matching Altirra command-line switches.
        * ``debugbrkrun`` — ``"true"``/``"false"``: break at EXE run
          address.

        Hardware/device changes that require it trigger a cold reset
        while preserving pause state.
        """
        if key is None:
            return self._cmd_ok("CONFIG")
        if value is None:
            return self._cmd_ok(f"CONFIG {key}")
        return self._cmd_ok(f"CONFIG {key} {value}")

    def config_many(self, **settings: str) -> dict:
        """Set several configuration keys in one call, e.g.
        ``config_many(machine="800XL", basic="false", video="ntsc")``.
        Convenience wrapper: the wire protocol only sets one key per
        ``CONFIG`` call, so this issues one call per keyword argument,
        in the order given, stopping at the first key that fails (so
        a bad ``memory`` value doesn't leave ``machine``/``video``
        applied around it).

        Several keys (``machine``, ``video``, ``memory``, ...) each
        independently trigger a cold reset (see :meth:`config`'s
        table); setting more than one of them in a single call
        cold-resets the simulator once per such key, in argument
        order, not just once overall.

        Returns ``{"ok": bool, "results": {key: response_or_error}}``.
        """
        results: Dict[str, Any] = {}
        for key, value in settings.items():
            try:
                results[key] = self.config(key, str(value))
            except RemoteError as e:
                results[key] = {"ok": False, "error": str(e)}
                break
        return {"ok": all(r.get("ok", True) for r in results.values()), "results": results}

    def macro(self, steps: List[Dict[str, Any]], stop_on_error: bool = True) -> dict:
        """Run a whole sequence of Bridge calls in one call. See
        :mod:`altirra_bridge.macro` for the step shape and semantics
        (most steps are a passthrough to the identically-named method
        on this class; ``wait_text``/``wait_expr`` are composite poll
        loops; ``config`` fans out to :meth:`config_many`).
        """
        from .macro import run_macro
        return run_macro(self, steps, stop_on_error=stop_on_error)

    def device_list(self) -> dict:
        """List installed devices and bridge quick-add device tags."""
        return self._cmd_ok("DEVICE_LIST")

    def device_get(self, tag: str) -> dict:
        """Return presence, settings, health, and diagnostics for a tag or
        stable device-tree path returned by :meth:`device_list`."""
        return self._cmd_ok("DEVICE_GET " + _quote_token(tag))

    def device_add(self, tag: str, parent: str = "/", **settings) -> dict:
        """Add a new device at an explicit device-tree location.

        ``parent="/"`` selects the root. Child devices use a bus path such
        as ``/printer/parport``. The returned ``path`` uniquely identifies
        the new instance for later queries, updates, or removal.
        """
        opts = [_quote_token(f"parent={parent}")]
        for key, value in settings.items():
            if isinstance(value, bool):
                value = "true" if value else "false"
            opts.append(_quote_token(f"{key}={value}"))
        return self._cmd_ok(
            f"DEVICE_ADD {_quote_token(tag)} " + " ".join(opts))

    def device_set(self, tag: str, enabled: bool = True, **settings) -> dict:
        """Add/reconfigure or remove a device.

        Settings are encoded as quoted ``key=value`` tokens. Common quick
        tags include ``vbxe``, ``covox``, ``soundboard``, ``rapidus``, and
        ``slightsid``. Descriptor load or compilation errors for custom
        devices raise :class:`RemoteError`; the exception's ``response``
        retains device diagnostics.
        """
        state = "on" if enabled else "off"
        opts = []
        for key, value in settings.items():
            if isinstance(value, bool):
                value = "true" if value else "false"
            opts.append(_quote_token(f"{key}={value}"))
        suffix = (" " + " ".join(opts)) if opts else ""
        return self._cmd_ok(f"DEVICE_SET {tag} {state}{suffix}")

    def device_remove(self, tag: str) -> dict:
        """Remove one non-internal device by tag or device-tree path."""
        return self._cmd_ok("DEVICE_REMOVE " + _quote_token(tag))

    def device_clear(self) -> dict:
        """Remove all non-internal devices."""
        return self._cmd_ok("DEVICE_CLEAR")

    def enable_modern_addons(self) -> dict:
        """Enable 1088K RAM, Stereo POKEY, VBXE, Covox, SoundBoard, Rapidus."""
        return self.config("addons", "modern")

    def disable_modern_addons(self) -> dict:
        """Disable the modern add-on device set, leaving memory size alone."""
        return self.config("addons", "stock")

    # ------------------------------------------------------------------
    # Phase 4 commands — rendering (SCREENSHOT / RAWSCREEN / RENDER_FRAME)
    # ------------------------------------------------------------------

    def screenshot(self, path: Optional[str] = None) -> bytes:
        """Capture the last GTIA frame as a PNG.

        * With ``path=None`` (default): returns PNG bytes inline.
        * With ``path="/tmp/foo.png"``: writes the PNG to the
          server-side filesystem and returns its bytes from disk on
          the client side is the caller's job. The returned value is
          an empty ``bytes`` object in that case (the PNG lives on
          the server).

        On headless ``AltirraBridgeServer`` a null display backend
        keeps ``mpLastFrame`` populated, so this works with or without
        a GUI window attached.
        """
        import base64
        if path is None:
            resp = self._cmd_ok("SCREENSHOT inline=true")
            return base64.b64decode(resp["data"])
        else:
            self._cmd_ok(f"SCREENSHOT path={path}")
            return b""

    def rawscreen(self, path: Optional[str] = None) -> "RawFrame":
        """Capture the last GTIA frame as a raw XRGB8888 little-endian
        buffer. Bytes on the wire are B, G, R, 0 per pixel (native
        little-endian order).

        Returns a :class:`RawFrame` with ``width``, ``height``,
        ``stride`` and ``pixels`` (the raw bytes). Use :meth:`pixels_rgba`
        to convert to R, G, B, A order if your downstream consumer
        (e.g. PIL ``Image.frombytes``) expects that.
        """
        import base64
        if path is None:
            resp = self._cmd_ok("RAWSCREEN inline=true")
            return RawFrame(
                width=int(resp["width"]),
                height=int(resp["height"]),
                stride=int(resp["stride"]),
                pixels=base64.b64decode(resp["data"]),
            )
        else:
            resp = self._cmd_ok(f"RAWSCREEN path={path}")
            return RawFrame(
                width=int(resp["width"]),
                height=int(resp["height"]),
                stride=int(resp["stride"]),
                pixels=b"",
            )

    def render_frame(self) -> bytes:
        """Alias for :meth:`screenshot()` (inline PNG). Reserved for a
        future extension that accepts a state-override block.
        """
        import base64
        resp = self._cmd_ok("RENDER_FRAME")
        return base64.b64decode(resp["data"])

    # ------------------------------------------------------------------
    # Phase 5a commands — debugger introspection
    # ------------------------------------------------------------------

    def disasm(self, addr: int, count: int = 1) -> list:
        """Disassemble ``count`` instructions starting at ``addr``.

        Returns a list of dicts with keys ``addr``, ``length``,
        ``bytes`` (list of hex strings), ``text``, ``next``. The
        ``text`` field uses Altirra's disassembler — symbol
        resolution (COLDSV, SIOV, etc.) and auto-selection of
        6502/65C02/65C816 mode come for free.
        """
        resp = self._cmd_ok(f"DISASM ${addr:x} {count}")
        return resp.get("insns", [])

    def _history(self, count: int, compact: bool,
                 fields: Optional[Union[str, Sequence[str]]],
                 pc_start: Optional[int], pc_end: Optional[int]) -> dict:
        cmd = f"HISTORY {count:d}"
        if compact:
            cmd += " format=compact"
        if fields is not None:
            names = fields if isinstance(fields, str) else ",".join(fields)
            cmd += " " + _quote_token("fields=" + names)
        if pc_start is not None:
            cmd += f" pc_start=${pc_start:x}"
        if pc_end is not None:
            cmd += f" pc_end=${pc_end:x}"
        return self._cmd_ok(cmd)

    def history_compact(self, count: int = 64, *,
                        fields: Optional[Union[str, Sequence[str]]] = None,
                        pc_start: Optional[int] = None,
                        pc_end: Optional[int] = None) -> dict:
        """Return columns and rows for the newest matching instructions.

        fields is a list of names or a comma-separated string. PC bounds
        select the half-open interval [pc_start, pc_end).
        """
        return self._history(count, True, fields, pc_start, pc_end)

    def history(self, count: int = 64, *,
                fields: Optional[Union[str, Sequence[str]]] = None,
                pc_start: Optional[int] = None,
                pc_end: Optional[int] = None) -> list:
        """Return the last ``count`` CPU history entries, oldest
        first. Each entry has ``cycle``, ``pc``, ``op``,
        ``a``/``x``/``y``/``s``/``p``, ``ea``, ``irq``, ``nmi``; on a
        65C816, also ``k`` (program bank), ``b`` (data bank), ``sh``
        (high byte of the stack pointer), ``e`` (emulation flag) and
        ``bytes``, the instruction's four bytes.

        Recording is off by default: ``config("history", "true")``
        before the run, ``history(n)`` after it. Altirra keeps a
        131072-entry ring buffer; ``count`` is capped server-side at
        4096. This is the single biggest RE primitive AltirraBridge
        exposes over the pyA8 reference.
        """
        resp = self._history(count, False, fields, pc_start, pc_end)
        return resp.get("entries", [])

    def eval_expr(self, expr: str) -> int:
        """Evaluate a debugger expression against the current CPU
        state. The expression syntax is the one Altirra's ``.printf``
        and conditional breakpoints use — ``pc``, ``a``, ``x``, ``y``,
        ``dw($fffc)`` (word deref), ``db($80)`` (byte deref), symbol
        names, arithmetic and bitwise operators.

        Returns the integer result (may be negative).
        """
        resp = self._cmd_ok(f"EVAL {expr}")
        v = resp["value"]
        if isinstance(v, int) and v >= 0x80000000:
            v -= 0x100000000
        return v

    def callstack(self, count: int = 64) -> list:
        """JSR/RTS call-stack walk. Returns a list of frames, each
        with ``pc`` (return address), ``sp``, ``p``.
        """
        resp = self._cmd_ok(f"CALLSTACK {count}")
        return resp.get("frames", [])

    def memmap(self) -> list:
        """Decoded memory layout: list of regions with ``name``,
        ``lo``, ``hi``, ``kind`` (``ram``/``rom``/``io``), ``note``.
        Derived from PIA PORTB + cartridge state.
        """
        resp = self._cmd_ok("MEMMAP")
        return resp.get("regions", [])

    def bank_info(self) -> dict:
        """PORTB-decoded banking state: ``os_rom``, ``basic_enabled``,
        ``selftest_rom``, ``cpu_bank_at_window``,
        ``antic_bank_at_window``, ``xe_bank`` (0..3).
        """
        return self._cmd_ok("BANK_INFO")

    def cart_info(self) -> dict:
        """Cartridge info: ``present``, ``mode`` (numeric
        ``ATCartridgeMode``), ``size``, ``bank``.
        """
        return self._cmd_ok("CART_INFO")

    def pmg(self) -> dict:
        """Decoded player/missile state: ``hposp``/``hposm`` (4-entry
        lists), ``sizep``/``sizem``, ``grafp``/``grafm``, ``colpm``,
        ``colpf``, ``colbk``, ``prior``, ``vdelay``, ``gractl``, plus
        the collision read-side: ``coll_mpf``, ``coll_ppf``,
        ``coll_mpl``, ``coll_ppl``.
        """
        return self._cmd_ok("PMG")

    def audio_state(self) -> dict:
        """Decoded POKEY per-channel state: ``audctl``, ``skctl``, flags
        (``nine_bit_poly``, ``two_tone``, ``join_1_2``, etc.), and a
        ``channels`` list of 4 dicts with ``audf``, ``audc``, ``volume``,
        ``distortion``, ``clock`` (``"64kHz"``/``"15kHz"``/``"1.79MHz"``),
        ``period_cycles``, and ``freq_hz``. ``freq_hz`` is ``None``
        when the channel has no waveform output.
        """
        return self._cmd_ok("AUDIO_STATE")

    # ------------------------------------------------------------------
    # Phase 5b commands — breakpoints, symbols, memsearch, profiler,
    # verifier
    # ------------------------------------------------------------------

    def bp_set(self, addr: int, condition: Optional[str] = None) -> int:
        """Set a PC breakpoint at ``addr``. With ``condition``, the
        debugger only halts when the expression is non-zero at the
        PC. Returns the assigned breakpoint id.

        The condition runs through Altirra's expression evaluator
        (same syntax as :meth:`eval_expr`).
        """
        cmd = f"BP_SET ${addr:x}"
        if condition is not None:
            cmd += " " + _quote_token(f"condition={condition}")
        return int(self._cmd_ok(cmd)["id"])

    def bp_clear(self, bp_id: int) -> dict:
        """Clear a single breakpoint by id."""
        return self._cmd_ok(f"BP_CLEAR {bp_id}")

    def bp_clear_all(self) -> dict:
        """Clear every user breakpoint."""
        return self._cmd_ok("BP_CLEAR_ALL")

    def bp_list(self) -> list:
        """List every active breakpoint. Each entry has ``id``,
        ``addr``, ``length``, ``pc``, ``read``, ``write``,
        ``oneshot``, ``continue_on_hit``, ``conditional``.
        """
        resp = self._cmd_ok("BP_LIST")
        return resp.get("breakpoints", [])

    def watch_set(self, addr: int, mode: str = "r") -> list:
        """Set an access (read/write) breakpoint at ``addr``.

        ``mode`` is one of ``"r"``, ``"w"``, ``"rw"``. Returns a list
        of breakpoint ids (``rw`` creates two — one read, one write).

        Range watches aren't supported by the underlying Altirra API;
        set one watch per address.
        """
        resp = self._cmd_ok(f"WATCH_SET ${addr:x} mode={mode}")
        return list(resp.get("ids", []))

    def sym_load(self, path: str) -> int:
        """Load a MADS ``.lab``/``.lbl``/``.lst``, DEBUG.COM, or
        Altirra ``.sym`` symbol file. Returns the assigned module id.
        """
        resp = self._cmd_ok(f"SYM_LOAD {path}")
        return int(resp["module_id"])

    def sym_unload(self, module_id: int) -> bool:
        """Unload the symbol module returned by :meth:`sym_load`.
        Returns whether that module id was one this client loaded
        (a module Altirra loaded itself, e.g. kernel symbols, isn't
        tracked here and reports ``False`` even though the debugger
        still forgets it).
        """
        resp = self._cmd_ok(f"SYM_UNLOAD {module_id}")
        return bool(resp.get("unloaded", False))

    def sym_clear_all(self) -> int:
        """Unload every symbol module loaded via :meth:`sym_load` in
        this session (modules Altirra loaded itself are left alone).
        Returns the number of modules removed.
        """
        resp = self._cmd_ok("SYM_CLEAR_ALL")
        return int(resp.get("cleared", 0))

    def sym_resolve(self, name: str) -> int:
        """Resolve a symbol ``name`` to its address."""
        resp = self._cmd_ok(f"SYM_RESOLVE {name}")
        return int(resp["value"])

    def sym_lookup(self, addr: int, flags: str = "rwx") -> dict:
        """Reverse symbol lookup: nearest symbol at or before ``addr``.
        Returns ``{name, base, offset}`` or raises :class:`RemoteError`
        if no symbol matches.

        ``flags`` restricts by symbol kind: ``r``/``w``/``x`` or any
        combination.
        """
        return self._cmd_ok(f"SYM_LOOKUP ${addr:x} flags={flags}")

    def memsearch(self, pattern: bytes, start: int = 0,
                  end: int = 0x10000) -> list:
        """Linear scan ``[start, end)`` for byte pattern ``pattern``.
        Returns a list of hit addresses (hex strings).

        The server caps the hit count at 1024. Use iter_memsearch()
        for a full search. Works over the CPU view (banking-aware).
        """
        hex_pat = pattern.hex()
        resp = self._cmd_ok(
            f"MEMSEARCH {hex_pat} start=${start:x} end=${end:x}")
        return list(resp.get("hits", []))

    def memsearch_page(self, pattern: Union[bytes, str], start: int = 0,
                       end: int = 0x10000, limit: int = 1024) -> dict:
        """Search for bytes or a hex string and include continuation metadata."""
        if isinstance(pattern, str):
            try:
                pattern = bytes.fromhex(pattern)
            except ValueError as e:
                raise BridgeError("expected a hexadecimal byte pattern") from e
        if not pattern or not 1 <= limit <= 1024:
            raise BridgeError("expected a nonempty pattern and limit 1..1024")
        resp = self._cmd_ok(
            f"MEMSEARCH {pattern.hex()} start=${start:x} end=${end:x} limit={limit:d}")
        if "has_more" not in resp or "next_start" not in resp:
            raise BridgeError("server does not support paginated MEMSEARCH")
        return resp

    def iter_memsearch(self, pattern: Union[bytes, str], start: int = 0,
                       end: int = 0x10000, limit: int = 1024) -> Iterator[str]:
        """Yield every matching hex address. Pause first for a stable view."""
        while True:
            page = self.memsearch_page(pattern, start, end, limit)
            yield from page["hits"]
            if not page["has_more"]:
                return
            cursor = page["next_start"]
            if not isinstance(cursor, str) or not cursor.startswith("$"):
                raise BridgeError("invalid MEMSEARCH continuation")
            try:
                next_start = int(cursor[1:], 16)
            except ValueError as e:
                raise BridgeError("invalid MEMSEARCH continuation") from e
            if not start < next_start < end:
                raise BridgeError("MEMSEARCH continuation outside remaining range")
            start = next_start

    # --- Profiler ---

    @staticmethod
    def _session_arg(session_id: Optional[int]) -> str:
        return "" if session_id is None else f" session_id={session_id:d}"

    def profile_start(self, mode: str = "insns", *, restart: bool = False,
                      session_id: Optional[int] = None) -> dict:
        """Start the CPU profiler.

        ``mode`` is ``"insns"`` (default, flat per-address hot list),
        ``"functions"``, ``"callgraph"`` (enables
        :meth:`profile_dump_tree`), or ``"basicblock"``.
        """
        cmd = "PROFILE_START " + _quote_token("mode=" + mode)
        if restart:
            cmd += " restart=true"
        return self._cmd_ok(cmd + self._session_arg(session_id))

    def profile_stop(self, *, session_id: Optional[int] = None) -> dict:
        """Stop the profiler. Must be called before ``profile_dump*``
        to read the completed recording. Set session_id to guard against
        stopping a different capture.
        """
        return self._cmd_ok("PROFILE_STOP" + self._session_arg(session_id))

    def profile_status(self) -> dict:
        """Return profiler enabled/running flags, owner and session_id."""
        return self._cmd_ok("PROFILE_STATUS")

    def profile_dump(self, top: int = 32, *, session_id: Optional[int] = None) -> dict:
        """Dump the top ``top`` hot addresses. Returns a dict with
        ``total_cycles``, ``total_insns``, ``count``, and ``hot``
        (list of ``{addr, addr24, gaddr, cycles, insns, calls}``).

        Requires :meth:`profile_stop` first. Repeated dumps read the
        cached session until the next :meth:`profile_start`. ``addr24``
        is the low 24 bits of ``gaddr``; mapped-memory records may encode
        a cartridge or PORTB bank rather than the CPU program bank.
        """
        return self._cmd_ok(f"PROFILE_DUMP top={top}" + self._session_arg(session_id))

    def profile_dump_tree(self, *, session_id: Optional[int] = None) -> list:
        """Dump the hierarchical call tree. Only valid in ``callgraph``
        mode. Returns a list of nodes with ``ctx``, ``parent``,
        ``addr``, ``addr24``, ``gaddr``, ``calls``, ``excl_cycles``, ``excl_insns``,
        ``incl_cycles``, ``incl_insns``. Walk the parent chain to
        render the tree.
        """
        resp = self._cmd_ok("PROFILE_DUMP_TREE" + self._session_arg(session_id))
        return resp.get("nodes", [])

    # --- Verifier ---

    def verifier_status(self) -> dict:
        """Return ``{"enabled": bool, "flags": "$xxx"}``."""
        return self._cmd_ok("VERIFIER_STATUS")

    def verifier_set(self, flags: Optional[int] = None) -> dict:
        """Enable the CPU verifier with the given flag bitmask, or
        disable it if ``flags`` is ``None`` or ``0``.

        Flag bits (from Altirra's ``verifier.h``):
        ``UndocumentedKernelEntry = 0x01``, ``RecursiveNMI = 0x02``,
        ``InterruptRegs = 0x04``, ``64KWrap = 0x08``,
        ``AbnormalDMA = 0x10``, ``AddressZero = 0x20``,
        ``LoadingOverDisplayList = 0x40``,
        ``CallingConventionViolations = 0x80``,
        ``NonCanonicalHardwareAddress = 0x100``, ``StackWrap = 0x200``,
        ``StackInZP816 = 0x400``.
        """
        if not flags:
            return self._cmd_ok("VERIFIER_SET flags=off")
        return self._cmd_ok(f"VERIFIER_SET flags=0x{flags:x}")

    # ------------------------------------------------------------------
    # Internal: send/recv
    # ------------------------------------------------------------------

    def _cmd_ok(self, command: str) -> dict:
        resp = self._send_command(command)
        if not resp.get("ok"):
            raise RemoteError(resp.get("error", "remote error"), resp)
        return resp

    def _send_command(self, command: str) -> dict:
        if self._sock is None:
            raise BridgeError("not connected")
        if "\n" in command or "\r" in command:
            raise BridgeError("expected a single Bridge command")
        with self._budget():
            data = (command + "\n").encode("utf-8")
            self._sock.settimeout(self._remaining())
            self._sock.sendall(data)
            line = self._recv_line()
            try:
                reply = json.loads(line.decode("utf-8"))
            except (ValueError, RecursionError) as e:
                raise BridgeError(f"invalid Bridge JSON ({len(line)} bytes)") from e
            if not isinstance(reply, dict) or type(reply.get("ok")) is not bool:
                raise BridgeError("malformed Bridge reply")
            return reply

    def _recv_line(self) -> bytearray:
        assert self._sock is not None
        offset = 0
        while True:
            end = self._recv_buf.find(b"\n", offset)
            if end >= 0:
                line = self._recv_buf[:end]
                del self._recv_buf[:end + 1]
                return line
            offset = len(self._recv_buf)
            self._sock.settimeout(self._remaining())
            chunk = self._sock.recv(65536)
            if not chunk:
                raise BridgeError("peer closed connection before a complete reply")
            self._recv_buf.extend(chunk)
