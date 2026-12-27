"""Exercise the Bridge wire format and SDK against a real paused emulator."""
import pytest

from .test_netplay_input import bridge, emu
from altirra_bridge import RemoteError


def test_history_projection_and_pc_range(emu):
    with bridge(emu) as c:
        c.config("history", "true")
        c.frame(5)
        history = c.history()
        assert len(history) == 64
        compact = c.history_compact()
        assert compact["columns"] == list(history[0])
        assert compact["rows"] == [list(row.values()) for row in history]

        pc = history[-1]["pc"]
        address = int(pc[1:], 16)
        matches = [row for row in history if row["pc"] == pc]
        result = c.history_compact(len(matches), fields=["op", "cycle", "pc"],
                                   pc_start=address, pc_end=address + 1)
        assert result["columns"] == ["op", "cycle", "pc"]
        assert result["rows"] == [[row["op"], row["cycle"], pc] for row in matches]
        assert c.history(1, fields="pc") == [{"pc": pc}]
        for bad in ("fields=pc,pc", "fields=unknown", "fields=pc,",
                    "format=bad", "pc_start=1 pc_end=1", "pc_end=65537"):
            with pytest.raises(RemoteError):
                c._cmd_ok("HISTORY " + bad)


def test_memsearch_continuation(emu):
    with bridge(emu) as c:
        c.memload(0x2000, b"\xAA" * 1027)
        # 1026 overlapping 2-byte matches. Preserve the legacy cap.
        hits = c.memsearch(b"\xAA\xAA", 0x2000, 0x2403)
        assert len(hits) == 1024
        page = c.memsearch_page("aaaa", 0x2000, 0x2403)
        assert page["hits"] == hits
        assert page["has_more"] and page["next_start"] == "$2400"
        last = c.memsearch_page("aaaa", 0x2400, 0x2403, limit=2)
        assert last["hits"] == ["$2400", "$2401"]
        assert not last["has_more"] and last["next_start"] is None
        assert list(c.iter_memsearch("aaaa", 0x2000, 0x2403)) == hits + last["hits"]
        assert list(c.iter_memsearch("abcd", 0x2000, 0x2403)) == []
        for limit in (0, 1025):
            with pytest.raises(RemoteError):
                c._cmd_ok(f"MEMSEARCH aa limit={limit}")


def test_profile_sessions(emu):
    with bridge(emu) as c:
        first = c.profile_start()["session_id"]
        assert first and c.profile_status()["owner"] == "bridge"
        c.frame(5)
        with pytest.raises(RemoteError, match="already running"):
            c.profile_start()
        assert c.profile_stop(session_id=first)["session_id"] == first
        data = c.profile_dump(session_id=first)
        assert data["total_insns"] > 0
        assert c.profile_dump() == data

        second = c.profile_start()["session_id"]
        assert second != first
        with pytest.raises(RemoteError, match="mismatch"):
            c.profile_start(restart=True, session_id=first)
        third = c.profile_start("callgraph", restart=True, session_id=second)["session_id"]
        assert third != second
        c.frame(5)
        with pytest.raises(RemoteError, match="mismatch"):
            c.profile_stop(session_id=second)
        assert c.profile_stop()["session_id"] == third
        for dump in (c.profile_dump, c.profile_dump_tree):
            with pytest.raises(RemoteError, match="mismatch"):
                dump(session_id=second)
        assert c.profile_dump_tree(session_id=third)
        assert c.profile_dump_tree(session_id=third) == c.profile_dump_tree()
        c._cmd_ok("FRESH")
        assert c.profile_status()["session_id"] == 0
        assert c.profile_start()["session_id"] != third
        c.profile_stop()


def test_bridge_respects_profile_view(emu):
    emu.send("set_window_size 1280 800")
    emu.send("run_command Debug.ToggleDebugger")
    emu.wait_frames(5)
    emu.send("run_command Pane.ProfileView")
    emu.wait_frames(5)
    with bridge(emu) as c:
        c.profile_start()
        c.frame(3)
        c.profile_stop()
        # The UI takes its own capture before the first Bridge dump.
        emu.click("Profile View", "Run+Profile")
        emu.wait_frames(5)
        assert c.profile_status()["owner"] == "ui"
        with pytest.raises(RemoteError, match="UI profiler"):
            c.profile_start(restart=True)
        with pytest.raises(RemoteError, match="UI profiler"):
            c.profile_stop()
        emu.click("Profile View", "Stop")
        emu.wait_frames(4)
        assert c.profile_dump()["total_insns"] > 0

        # A manual UI stop of a Bridge capture transfers it to the UI.
        c.profile_start()
        c.frame(3)
        c.ping()
        emu.wait_frames(4)
        emu.click("Profile View", "Stop")
        emu.wait_frames(4)
        assert c.profile_status()["owner"] == "none"
        assert "Main" in emu.get_item_labels("##ProfileRecords")
