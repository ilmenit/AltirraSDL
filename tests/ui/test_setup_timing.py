"""Both first-run flows use the live profile's timing controls."""

import pytest

from .harness import AltirraTestHarness
from .test_explorers import click


@pytest.fixture
def launch(request, tmp_path, monkeypatch):
    monkeypatch.setenv("SDL_VIDEO_DRIVER", "dummy")
    monkeypatch.setenv("SDL_AUDIO_DRIVER", "dummy")
    monkeypatch.setenv("ALTIRRA_DISPLAY_BACKEND", "sdlrenderer")
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))
    return lambda mode: AltirraTestHarness(
        executable=request.config.getoption("--emu-path"),
        extra_args=["--ui-mode", mode])


def timing(emu):
    state = emu.query_state()["state"]["timing"]
    return state["runAheadFrames"], state["frameDelayMs"], state["skipMode"]


def advance(emu, window, button, pages):
    for page in pages:
        click(emu, window, button)
        assert emu.query_state()["state"]["setupWizard"]["page"] == page


def test_desktop_setup_timing(launch, tmp_path):
    window = "First Time Setup"
    with launch("desktop") as emu:
        emu.wait_frames(5)
        advance(emu, window, "Next >", (1, 3, 2, 5))
        assert timing(emu) == (0, 0, 0)
        click(emu, window, "Efficient")
        assert timing(emu) == (0, 0, 1)
        click(emu, window, "Standard")
        assert timing(emu) == (0, 0, 0)
        click(emu, window, "Responsive")
        assert timing(emu) == (1, 4, 0)
        assert '"View: Run ahead" = 1' in (tmp_path / "altirra/settings.ini").read_text()
        advance(emu, window, "Next >", (10, 11, 20, 21, 30))
        click(emu, window, "Convenient")
        advance(emu, window, "Next >", (32,))
        stereo = emu.find_item(window, "Stereo POKEY (dual chip audio)")
        assert stereo and not stereo["checked"]
        advance(emu, window, "Next >", (35, 40))
        click(emu, window, "Finish")
        assert not emu.get_dialog_state("SetupWizard")

    with launch("desktop") as emu:
        assert timing(emu) == (1, 4, 0)


def test_quick_setup_to_full_gaming_wizard(launch, tmp_path):
    window = "##FirstRun"
    with launch("gaming") as emu:
        emu.send("set_window_size 600 1080")
        emu.wait_frames(6)
        click(emu, window, "Responsive")
        assert timing(emu) == (1, 4, 0)
        addons = "Modern-demo hardware add-ons"
        assert not emu.find_item(window, addons)["checked"]
        click(emu, window, addons)
        click(emu, window, "Standard")
        click(emu, window, "Responsive")
        assert emu.find_item(window, addons)["checked"]
        click(emu, window, addons)
        click(emu, window, "More options...")
        profile = tmp_path / "altirra/settings.ini"
        assert '"FirstRunComplete" = 1' in profile.read_text()
        window = "##MobileSetupWizard"
        advance(emu, window, "Next", (1, 3, 2, 5))
        assert timing(emu) == (1, 4, 0)
        click(emu, window, "Standard")
        assert timing(emu) == (0, 0, 0)
        assert '"View: Run ahead" = 0' in profile.read_text()
        advance(emu, window, "Next", (10, 11, 20, 21, 30, 32))
        stereo = emu.find_item(window, "Stereo POKEY")
        assert stereo and not stereo["checked"]
        advance(emu, window, "Next", (35, 40))
        click(emu, window, "Done")
        assert not emu.get_dialog_state("SetupWizard")
        assert timing(emu) == (0, 0, 0)


def test_quick_setup_saves_and_does_not_repeat(launch):
    with launch("gaming") as emu:
        emu.send("set_window_size 600 1080")
        emu.wait_frames(6)
        click(emu, "##FirstRun", "Responsive")
        click(emu, "##FirstRun", "Skip - Use Built-in AltirraOS")
        assert not emu.list_items("##FirstRun")
        assert timing(emu) == (1, 4, 0)
    with launch("gaming") as emu:
        emu.wait_frames(6)
        assert not emu.list_items("##FirstRun")
        assert timing(emu) == (1, 4, 0)


def test_fresh_gaming_direct_launch_skips_setup(launch, tmp_path):
    import struct

    image = tmp_path / "direct.xex"
    image.write_bytes(struct.pack("<HHH3BHHH", 0xFFFF, 0x2000, 0x2002,
                                  0x4C, 0x00, 0x20, 0x02E0, 0x02E1, 0x2000))
    harness = launch("gaming")
    harness.extra_args.extend(["--run", str(image)])
    with harness as emu:
        emu.wait_frames(10)
        state = emu.query_state()["state"]
        assert state["mobile"]["gameLoaded"]
        assert state["sim"]["running"]
        assert not emu.list_items("##FirstRun")
        assert not emu.get_dialog_state("SetupWizard")
