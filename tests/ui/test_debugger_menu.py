"""Debug menu states and actions must match keyboard command dispatch."""
import sys

import pytest


@pytest.mark.skipif(sys.platform == "darwin", reason="macOS uses a native menu")
def test_debug_execution_menu(emu):
    def menu(opened, running):
        emu.wait_frames(4)
        emu.click("##MainMenuBar", "Debug")
        emu.wait_frames(4)
        items = {item["label"]: item for item in emu.list_items()
                 if item["window"].startswith("Debug###Menu_")}
        for label, name, enabled in (
            ("Run/Break", "RunStop", True),
            ("Break", "Break", running),
            ("Step Into", "StepInto", opened and not running),
            ("Step Over", "StepOver", opened and not running),
            ("Step Out", "StepOut", opened and not running),
            ("Toggle Breakpoint", "ToggleBreakpoint", opened),
            ("New Breakpoint...", "NewBreakpoint", opened),
        ):
            assert emu.send(f"query_command Debug.{name}")["enabled"] is enabled
            assert items[label]["disabled"] is not enabled, label
        return items["Run/Break"]["window"]

    # Pausing the emulator alone must not enable debugger stepping.
    emu.pause()
    emu.click(menu(False, False), "Enable Debugger")
    emu.click(menu(True, False), "Run/Break")
    emu.click(menu(True, True), "Break")
    emu.wait_frames(5)
    assert not emu.get_sim_state()["running"]
    before = emu.get_sim_state()["emulationTick"]
    emu.click(menu(True, False), "Step Into")
    emu.wait_frames(5)
    after = emu.get_sim_state()
    assert not after["running"]
    assert after["emulationTick"] > before


def test_deferred_source_breakpoint(emu, tmp_path):
    source = tmp_path / "deferred.asm"
    source.write_text("start:\n    lda #$42\n    rts\n")
    emu.pause()
    assert emu.send(f"source_open_file {source}")["opened"]
    emu.wait_frames(6)
    count = emu.send("breakpoint_count")["count"]
    row = next(item for item in emu.list_items() if item["label"] == "    lda #$42")
    emu.send(f"right_click_at {row['x'] + 24} {row['y'] + row['h'] / 2}")
    emu.wait_frames(5)
    items = {item["label"]: item for item in emu.list_items()
             if item["window"].startswith("##Popup_")}
    # Source breakpoints can wait for symbols. Disassembly needs an address.
    assert items["Go to Disassembly"]["disabled"]
    action = items["Toggle Breakpoint"]
    assert not action["disabled"]
    emu.click(action["window"], action["label"])
    emu.wait_frames(5)
    assert emu.send("breakpoint_count")["count"] == count + 1
    # The keyboard command must remove the same breakpoint as the popup.
    emu.send("run_command Debug.ToggleBreakpoint")
    emu.wait_frames(3)
    assert emu.send("breakpoint_count")["count"] == count
