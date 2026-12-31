"""Load questions and desktop shortcuts use full-screen Gaming Mode screens."""
import struct
import time

import pytest

from .harness import AltirraTestHarness

MAPPER = "##MobileCartridgeMapper"
COMPAT = "##MobileCompatWarning"


@pytest.fixture
def launch(request, monkeypatch, tmp_path):
    config = tmp_path / "config"
    profile = config / "altirra"
    profile.mkdir(parents=True)
    (profile / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
        '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n'
        '"ShowTouchControls" = 1\n"AutoRestoreOnStart" = 0\n'
        '[User\\AltirraSDL\\Metadata]\n"FirstRunNudgeShown" = 1\n')
    monkeypatch.setenv("XDG_CONFIG_HOME", str(config))
    started = []

    def start(mode="gaming"):
        emu = AltirraTestHarness(executable=request.config.getoption("--emu-path"),
                                 startup_timeout=25, timeout=20,
                                 extra_args=["--ui-mode", mode])
        started.append(emu)
        emu.start()
        emu.send("set_window_size 480 854")
        emu.send("physical_focus gained")
        emu.wait_frames(4)
        return emu

    yield start
    for emu in started:
        emu.stop()


def wait_for(emu, condition, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        emu.wait_frames(2)
    assert condition()


def windows(emu):
    return {w["name"]: w for w in emu.query_state()["state"]["windows"]}


def open_windows(emu, name):
    return [w for title, w in windows(emu).items() if name in title]


def paused(emu):
    return emu.get_sim_state()["paused"]


def press(emu, key):
    emu.send(f"physical_key down {key}")
    emu.wait_frames(2)
    emu.send(f"physical_key up {key}")
    emu.wait_frames(4)


def assert_full_screen(emu, name):
    window = next(w for title, w in windows(emu).items() if title == name)
    assert (window["w"], window["h"]) == (480, 854)


def start_game(emu, tmp_path):
    game = tmp_path / "loop.xex"
    game.write_bytes(struct.pack("<HHH3BHHH", 0xFFFF, 0x2000, 0x2002,
                                 0x4C, 0x00, 0x20, 0x02E0, 0x02E1, 0x2000))
    emu.send(f"boot_image {game}")
    wait_for(emu, lambda: not paused(emu))
    emu.wait_frames(6)


def boot_unknown_cartridge(emu, tmp_path):
    path = tmp_path / "ambiguous.rom"
    path.write_bytes(b"\x5A" + b"\xEA" * 8191)
    emu.send(f"boot_image {path}")
    wait_for(emu, lambda: emu.find_item(MAPPER, "OK"))
    emu.wait_frames(3)


def test_cartridge_mapper_is_full_screen_and_loads(launch, tmp_path):
    emu = launch()
    boot_unknown_cartridge(emu, tmp_path)
    assert_full_screen(emu, MAPPER)
    assert not open_windows(emu, "Select Cartridge Mapper")

    def rows():
        return sum(i["window"].startswith(MAPPER) for i in emu.list_items())

    detected = rows()
    emu.click(MAPPER, "Show All")
    wait_for(emu, lambda: rows() > detected)
    emu.click(MAPPER, "OK")
    wait_for(emu, lambda: not open_windows(emu, MAPPER))
    wait_for(emu, lambda: not paused(emu))
    assert emu.mem_read(0xA000, 1) == [0x5A]


@pytest.mark.parametrize("key", ["Escape", "AC Back", None])
def test_cartridge_mapper_cancel_keeps_the_game(launch, tmp_path, key):
    emu = launch()
    start_game(emu, tmp_path)
    boot_unknown_cartridge(emu, tmp_path)
    if key:
        press(emu, key)
    else:
        emu.click(MAPPER, "Cancel")
    wait_for(emu, lambda: not open_windows(emu, MAPPER))
    emu.wait_frames(6)
    # Back answered the question. It must not also open the menu.
    assert not open_windows(emu, "##MobileMenu")
    assert emu.mem_read(0x2000, 3) == [0x4C, 0x00, 0x20]


@pytest.mark.parametrize("answer,stays_paused", [
    ("Boot anyway", False), ("Escape", False),
    ("Pause emulation to adjust manually", True)])
def test_compatibility_warning_choices(launch, tmp_path, answer, stays_paused):
    emu = launch()
    start_game(emu, tmp_path)
    emu.pause()
    emu.open_dialog("CompatWarning")
    wait_for(emu, lambda: open_windows(emu, COMPAT))
    emu.wait_frames(3)
    assert_full_screen(emu, COMPAT)
    assert not open_windows(emu, "Compatibility Warning")
    if answer == "Escape":
        press(emu, answer)
    else:
        emu.click(COMPAT, answer)
    wait_for(emu, lambda: not open_windows(emu, COMPAT))
    emu.wait_frames(4)
    assert paused(emu) is stays_paused
    assert not open_windows(emu, "##MobileMenu")


@pytest.mark.parametrize("command,screen,desktop", [
    ("Disk.DrivesDialog", "##MobileDiskMgr", "Disk drives"),
    ("File.GameLibrary", "##GameBrowser", "Game Library")])
def test_shortcuts_open_gaming_screens(launch, tmp_path, command, screen, desktop):
    emu = launch()
    start_game(emu, tmp_path)
    emu.send(f"run_command {command}")
    wait_for(emu, lambda: open_windows(emu, screen))
    assert not any(title.startswith(desktop) for title in windows(emu))
    assert paused(emu)
    if screen == "##MobileDiskMgr":
        press(emu, "Escape")
        wait_for(emu, lambda: open_windows(emu, "##MobileMenu"))
        press(emu, "Escape")
        wait_for(emu, lambda: not paused(emu))


def test_desktop_windows_do_not_follow_into_gaming_mode(launch):
    emu = launch("desktop")
    emu.open_dialog("SystemConfig")
    wait_for(emu, lambda: open_windows(emu, "Configure System"))
    emu.send("mobile_screen browser")
    wait_for(emu, lambda: open_windows(emu, "##GameBrowser"))
    emu.wait_frames(4)
    assert not open_windows(emu, "Configure System")
