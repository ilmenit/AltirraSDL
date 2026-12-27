#!/usr/bin/env python3
"""Verify frame completion, PC traps and snapshots on an actual 6502 loop."""

import json
import os
from pathlib import Path
import queue
import subprocess
import sys
import tempfile

from bridge_custom_device_test import start_stderr_reader, wait_for_token_file


def exercise(token):
    from altirra_bridge import AltirraBridge, RemoteError

    with AltirraBridge.from_token_file(str(token)) as client:
        client.pause()
        assert client.frame_status()["reason"] == "idle"
        client.boot_bare()
        client.config("history", "false")
        before = client.clock()["tick"]
        for options in ("", "frames=0", "frames=1000001", "frames=2 frames=3",
                        "frames=1 pc=$10000", "frames=1 memory=$ffff:2",
                        "frames=1 memory=0:4096,0:1", "frames=1 cpu=2",
                        "frames=1 history=4097", "frames=1 unexpected=0"):
            try:
                client._cmd_ok("RUN_UNTIL " + options)
            except RemoteError:
                continue
            raise AssertionError(options)
        assert before == client.clock()["tick"]
        # Stop on the parked JMP before changing its operands.
        stop = client.run_until(2, pc=0x060f)
        assert stop["reason"] == "pc" and stop["pc"] == "$060f", stop
        assert stop["paused"] and not client.clock()["running"]
        assert client.bp_list() == []
        # LDA #$42 / STA $0801 / INC $0803 / JMP $0700
        client.memload(0x700, bytes.fromhex("a9428d0108ee03084c0007"))
        client.memload(0x60f, bytes.fromhex("4c0007"))
        client.memload(0x800, bytes(5))
        tick = client.clock()["tick"]
        stop = client.run_until(120, pc=0x708, memory=[(0x800, 5)], history=8)
        assert stop["reason"] == "pc" and stop["stopped_early"], stop
        assert stop["frames_run"] == 0 and stop["frames"] == 120
        assert stop["cycles_run"] == client.clock()["tick"] - tick > 0
        assert dict(ok=True, **stop["cpu"]) == client.regs(), (stop["cpu"], client.regs())
        assert stop["cpu"]["PC"] == stop["pc"] == "$0708"
        assert stop["memory"] == [
            {"addr": "$0801", "before": "00", "after": "42"},
            {"addr": "$0803", "before": "00", "after": "01"},
        ], stop
        h = stop["history"]
        assert [r[h["columns"].index("pc")] for r in h["rows"]][-3:] == [
            "$0700", "$0702", "$0705"], h
        assert not client.config("history")["history"]
        assert client.frame_status() == {
            k: v for k, v in stop.items() if k not in ("cpu", "memory", "history")}
        immediate = client.run_until(1, pc=0x708, memory=[(0x800, 2), (0x803, 1)],
                                     changed_only=False, history=8, cpu=False)
        assert immediate["reason"] == "pc" and immediate["cycles_run"] == 0
        assert not immediate["history"]["rows"] and "cpu" not in immediate
        assert immediate["memory"] == [
            {"addr": "$0800", "before": "0042", "after": "0042"},
            {"addr": "$0803", "before": "01", "after": "01"},
        ]
        client.config("history", "true")
        cap = client.run_until(2, pc=0x1234, history=4, memory=[(0x800, 1)])
        assert cap["reason"] == "frame_limit" and cap["frames_run"] == 2, cap
        assert not cap["stopped_early"] and cap["memory"] == []
        assert cap["history"]["count"] == 4 and client.config("history")["history"]
        # A false condition at the target must not be deleted or reported.
        ignored = client.bp_set(0x708, "0")
        target = client.run_until(2, pc=0x708)
        assert target["reason"] == "pc" and "breakpoint_id" not in target
        assert [bp["id"] for bp in client.bp_list()] == [ignored]
        bp = client.bp_set(0x700)
        stopped = client.run_until(2, pc=0x705)
        assert stopped["reason"] == "breakpoint" and stopped["breakpoint_id"] == bp, stopped
        assert stopped["pc"] == "$0700"
        assert client.frame(7) == {"ok": True, "frames": 7}
        outcome = client.frame_status()
        assert outcome["reason"] == "breakpoint" and outcome["breakpoint_id"] == bp
        assert outcome["frames_run"] < 7 and outcome["stopped_early"]
        client.bp_clear(bp)
        client.bp_clear(ignored)
        watch, = client.watch_set(0x801, "w")
        outcome = client.run_frames_and_wait(3)
        assert outcome["reason"] == "breakpoint" and outcome["breakpoint_id"] == watch
        client.bp_clear(watch)
        outcome = client.run_frames_and_wait(2)
        assert outcome["reason"] == "completed" and outcome["frames_run"] == 2
        assert client.bp_list() == [] and "breakpoint_id" not in outcome
        client.config("history", "false")
        # A queued barrier must not receive the compound response.
        client._sock.settimeout(5)
        client._sock.sendall(b"RUN_UNTIL frames=1 cpu=0\nPING\n")
        with client._budget():
            assert json.loads(client._recv_line())["reason"] == "frame_limit"
            assert json.loads(client._recv_line()) == {"ok": True}
        # Disconnect with a long run pending. The next client must inherit
        # neither the PC trap nor temporary history, status or a queued reply.
        client._sock.sendall(b"RUN_UNTIL frames=1000000 pc=$1234 history=1\n")
    with AltirraBridge.from_token_file(str(token)) as client:
        assert client.frame_status()["reason"] == "idle"
        assert not client.config("history")["history"]
        assert client.run_frames_and_wait(1)["reason"] == "completed"
        client.quit()


def main():
    sys.path.insert(0, str(Path(sys.argv[2]).resolve()))
    with tempfile.TemporaryDirectory(prefix="altirra run test ") as td:
        env = dict(os.environ, TMPDIR=td, TEMP=td, TMP=td, XDG_CONFIG_HOME=td)
        proc = subprocess.Popen(
            [str(Path(sys.argv[1]).resolve()), "--bridge=tcp:127.0.0.1:0"],
            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE, text=True, env=env)
        lines, pending = [], queue.Queue()
        reader = start_stderr_reader(proc, lines, pending)
        try:
            exercise(wait_for_token_file(proc, pending))
            assert proc.wait(timeout=10) == 0
        except Exception:
            print("\n".join(lines), file=sys.stderr)
            raise
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            reader.join(timeout=5)
            proc.stderr.close()


if __name__ == "__main__":
    main()
