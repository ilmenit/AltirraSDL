"""Presentation controls on the real SDL loop with isolated profile storage."""
import time

import pytest

from .harness import AltirraTestHarness
from .test_explorers import click


@pytest.fixture
def launch(request, tmp_path, monkeypatch):
    monkeypatch.setenv("SDL_VIDEO_DRIVER", "dummy")
    monkeypatch.setenv("SDL_AUDIO_DRIVER", "dummy")
    monkeypatch.setenv("ALTIRRA_DISPLAY_BACKEND", "sdlrenderer")
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))
    return lambda: AltirraTestHarness(executable=request.config.getoption("--emu-path"),
                                      extra_args=["--pacing=realtime"])


def configure(tmp_path, skip, delay, queue):
    path = tmp_path / "altirra/settings.ini"
    path.parent.mkdir(exist_ok=True)
    path.write_text('[User\\AltirraSDL\\Profiles\\00000000]\n'
                    f'"View: Presentation skip" = {skip}\n'
                    f'"View: Frame delay ms" = {delay}\n'
                    f'"View: Frames in flight" = {queue}\n')


def test_invalid_profile_and_live_run_ahead(launch, tmp_path):
    configure(tmp_path, -1, 16, 4)
    with launch() as emu:
        emu.close_dialog("SetupWizard")
        emu.send("set_window_size 1280 900")
        timing = emu.query_state()["state"]["timing"]
        assert not timing["runAhead"]
        assert timing["skipMode"] == timing["frameDelayMs"] == 0
        assert timing["framesInFlight"] == 1
        emu.open_dialog("SystemConfig")
        emu.wait_frames(4)
        click(emu, "Configure System", "Speed")
        labels = emu.get_item_labels("Configure System")
        assert "Frame skipping" in labels and "Max frame delay" in labels
        assert "GPU frames in flight" not in labels
        click(emu, "Configure System", "Responsive")
        click(emu, "Configure System", "Run-ahead limit")
        click(emu, "##Combo_00", "3 frames")
        assert emu.query_state()["state"]["timing"]["runAheadFrames"] == 3
        assert emu.query_state()["state"]["timing"]["runAhead"]
        emu.close_dialog("SystemConfig")
        emu.send("quit")
        assert emu._proc.wait(10) == 0
    with launch() as emu:
        emu.resume()
        emu.wait_frames(10)
        timing = emu.query_state()["state"]["timing"]
        assert timing["runAheadFrames"] == 3
        assert timing["workNs"] > 0
        assert 0 <= timing["effectiveRunAhead"] <= 3


@pytest.mark.parametrize("mode", [2, 3])
def test_skip_preserves_running_and_stops_in_warp(launch, tmp_path, mode):
    configure(tmp_path, mode, 7, 3)
    with launch() as emu:
        emu.close_dialog("SetupWizard")
        emu.resume()
        emu.send("set_speed normal")
        start = emu.query_state()["state"]
        emu.wait_frames(12)
        end = emu.query_state()["state"]
        timing = end["timing"]
        assert (timing["skipMode"], timing["frameDelayMs"], timing["framesInFlight"]) == (mode, 7, 3)
        assert timing["skipped"] > start["timing"]["skipped"]
        assert end["sim"]["emulationTick"] > start["sim"]["emulationTick"]
        emu.send("set_speed turbo")
        emu.wait_frames(3)
        skipped = emu.query_state()["state"]["timing"]["skipped"]
        time.sleep(0.1)
        assert emu.query_state()["state"]["timing"]["skipped"] == skipped


def test_live_prediction_stops_for_netsio(launch, tmp_path):
    import socket

    configure(tmp_path, 0, 0, 1)
    with (tmp_path / "altirra/settings.ini").open("a") as profile:
        profile.write('"View: Run ahead" = 1\n')

    with launch() as emu:
        emu.close_dialog("SetupWizard")
        emu.resume()
        emu.send("set_speed normal")
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            status = emu.query_state()["state"]["timing"]["runAheadStatus"]
            if not status:
                break
            time.sleep(0.05)
        assert not status
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        emu.send(f"fujinet listen {port} 0 100")
        emu.wait_frames(6)
        assert emu.send("fujinet status")["listening"]
        state = emu.query_state()["state"]
        assert state["timing"]["runAheadStatus"] == "Peripheral attached"
        assert state["sim"]["running"]


def test_skip_suspends_when_online_input_owns_the_ports(launch, tmp_path):
    configure(tmp_path, 2, 0, 1)
    with launch() as emu:
        emu.close_dialog("SetupWizard")
        emu.resume()
        emu.wait_frames(6)
        emu.send("netplay_input begin")
        emu.wait_frames(4)
        before = emu.query_state()["state"]
        emu.wait_frames(8)
        after = emu.query_state()["state"]
        assert after["sim"]["emulationTick"] > before["sim"]["emulationTick"]
        assert after["timing"]["skipped"] == before["timing"]["skipped"]
        emu.send("netplay_input end")
        emu.wait_frames(8)
        assert emu.query_state()["state"]["timing"]["skipped"] > after["timing"]["skipped"]


def test_gaming_mode_live_controls_and_immediate_save(launch, tmp_path):
    profile = tmp_path / "altirra/settings.ini"
    profile.parent.mkdir()
    profile.write_text('[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
                       '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n')
    harness = launch()
    harness.extra_args.extend(["--ui-mode", "gaming"])
    with harness as emu:
        emu.send("set_window_size 480 900")
        emu.send("mobile_screen settings")
        emu.wait_frames(6)
        # Gaming Mode draws its category labels directly over selectables.
        categories = [item for item in emu.list_items("##MobileSettings")
                      if item["label"] == "##cat"]
        performance = categories[3]
        emu.send(f"click_at {performance['x'] + performance['w'] / 2} "
                 f"{performance['y'] + performance['h'] / 2}")
        emu.wait_frames(6)
        click(emu, "##MobileSettings", "Responsive")
        assert emu.query_state()["state"]["timing"]["runAhead"]
        assert '"View: Run ahead" = 1' in profile.read_text()
        click(emu, "##MobileSettings", "2")
        assert emu.query_state()["state"]["timing"]["runAheadFrames"] == 2
        assert '"View: Run ahead" = 2' in profile.read_text()
        click(emu, "##MobileSettings", "Auto")
        assert emu.query_state()["state"]["timing"]["skipMode"] == 1
        assert not emu.query_state()["state"]["timing"]["runAhead"]
        assert '"View: Run ahead" = 0' in profile.read_text()


def test_prediction_suspends_and_recovers_with_online_input(launch, tmp_path):
    configure(tmp_path, 0, 0, 1)
    with (tmp_path / "altirra/settings.ini").open("a") as profile:
        profile.write('"View: Run ahead" = 2\n')
    with launch() as emu:
        emu.resume()
        emu.wait_frames(10)
        emu.send("netplay_input begin")
        emu.wait_frames(4)
        timing = emu.query_state()["state"]["timing"]
        assert timing["runAheadFrames"] == 2
        assert timing["effectiveRunAhead"] == 0
        assert "Suspended" in timing["runAheadStatus"]
        emu.open_dialog("SystemConfig")
        emu.wait_frames(4)
        click(emu, "Configure System", "Speed")
        assert "Responsive" not in emu.get_item_labels("Configure System")
        emu.close_dialog("SystemConfig")
        emu.send("netplay_input end")
        emu.wait_frames(12)
        timing = emu.query_state()["state"]["timing"]
        assert timing["runAheadFrames"] == 2
        assert timing["runAheadStatus"] == ""
        assert timing["workNs"] > 0
