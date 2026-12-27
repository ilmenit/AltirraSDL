"""Profile View must describe what was recorded, even after options change."""
import pytest

from .harness import AltirraTestHarness


@pytest.fixture
def profiler(request, monkeypatch, tmp_path):
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))
    monkeypatch.setenv("SDL_VIDEODRIVER", "dummy")
    monkeypatch.setenv("SDL_AUDIODRIVER", "dummy")
    monkeypatch.setenv("ALTIRRA_DISPLAY_BACKEND", "sdlrenderer")
    with AltirraTestHarness(executable=request.config.getoption("--emu-path")) as emu:
        emu.close_dialog("SetupWizard")
        emu.send("set_window_size 1280 800")
        emu.send("run_command Debug.ToggleDebugger")
        emu.wait_frames(5)
        emu.send("run_command Pane.ProfileView")
        emu.wait_frames(5)
        yield emu


def choose_mode(emu, label):
    # ImGui's Combo doesn't publish its label to the item hook. Its frame
    # sits between these two buttons, immediately after Run+Profile.
    run = emu.find_item("Profile View", "Run+Profile")
    options = emu.find_item("Profile View", "Options")
    x = (run["x"] + run["w"] + options["x"]) / 2
    emu.send(f"click_at {x} {run['y'] + run['h'] / 2}")
    emu.wait_frames(3)
    emu.click("##Combo_00", label)
    emu.wait_frames(3)


def toggle_counter(emu, label):
    emu.click("Profile View", "Options")
    emu.wait_frames(3)
    item = emu.find_item("##Popup", label)
    assert item and not item["disabled"]
    emu.click(item["window"], label)
    emu.wait_frames(3)


def test_profile_capture_metadata(profiler):
    emu = profiler
    choose_mode(emu, "BASIC Lines")
    toggle_counter(emu, "Branch Taken")
    emu.click("Profile View", "Run+Profile")
    emu.wait_frames(8)
    assert not emu.find_item("Profile View", "Stop")["disabled"]
    toggle_counter(emu, "Branch Taken")
    toggle_counter(emu, "Page Crossing")
    choose_mode(emu, "Functions")
    emu.click("Profile View", "Stop")
    emu.wait_frames(4)
    columns = emu.get_item_labels("##ProfileRecords")
    assert "Line" in columns and "Address" not in columns
    # Scroll to the optional columns, which exceed the default pane width.
    table = emu.list_items("##ProfileRecords")[0]
    emu.send(f"click_at {table['x']+table['w']-24} {table['y']+table['h']-6}")
    emu.wait_frames(4)
    columns = emu.get_item_labels("##ProfileRecords")
    assert "Taken" in columns and "PageCross" not in columns
    assert "Main" in columns

    emu.click("Profile View", "Run+Profile")
    emu.wait_frames(8)
    emu.click("Profile View", "Stop")
    emu.wait_frames(4)
    columns = emu.get_item_labels("##ProfileRecords")
    assert "PageCross" in columns and "Taken" not in columns


def test_trace_cpu_profile_refresh(profiler):
    emu = profiler
    emu.send("run_command Debug.ShowTraceViewer")
    emu.wait_frames(4)
    emu.click("Performance Analyzer", "Start")
    emu.wait_frames(6)
    emu.click("Performance Analyzer", "Stop")
    emu.wait_frames(4)
    # Tab items don't publish labels. CPU Profile follows CPU History.
    panel = emu.list_items("##TVPanels")[0]
    emu.send(f"click_at {panel['x'] + 120} {panel['y'] + 12}")
    emu.wait_frames(4)
    for _ in range(3):
        assert "Clocks" in emu.get_item_labels("##CPUProfile")
        emu.click("##TVPanels", "Refresh")
        emu.wait_frames(3)
