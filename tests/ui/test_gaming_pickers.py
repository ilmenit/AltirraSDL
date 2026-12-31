"""File and folder pickers in Gaming Mode are full-screen and return cleanly."""
import time

import pytest

from .harness import AltirraTestHarness
from .test_explorers import click, make_disk

WIZARD = "##MobileSetupWizard"
BROWSER = "##FileBrowser"
PICKER = "##ATFileDialogFallback"
SIZE = (600, 1080)


@pytest.fixture
def files(tmp_path):
    folder = tmp_path / "files"
    (folder / "inner").mkdir(parents=True)
    make_disk(folder / "one.atr")
    return folder


@pytest.fixture
def emu(request, tmp_path, monkeypatch, files):
    monkeypatch.setenv("SDL_VIDEO_DRIVER", "dummy")
    monkeypatch.setenv("SDL_AUDIO_DRIVER", "dummy")
    monkeypatch.setenv("ALTIRRA_DISPLAY_BACKEND", "sdlrenderer")
    monkeypatch.setenv("HOME", str(files))  # where the pickers start
    config = tmp_path / "config"
    monkeypatch.setenv("XDG_CONFIG_HOME", str(config))
    (config / "altirra").mkdir(parents=True)
    settings = ('[User\\AltirraSDL\\Mobile]\n'
                f'"FileBrowserDir" = "{files.as_posix()}"\n')
    if getattr(request, "param", None) != "first run":
        settings = ('[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n' + settings
                    + '"FirstRunComplete" = 1\n')
    (config / "altirra/settings.ini").write_text(settings)
    with AltirraTestHarness(executable=request.config.getoption("--emu-path"),
                            extra_args=["--ui-mode", "gaming"]) as harness:
        harness.send("set_window_size %d %d" % SIZE)
        harness.wait_frames(6)
        yield harness


def wait_for(emu, condition, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        emu.wait_frames(2)
    assert condition()


def shown(emu, window):
    return bool(emu.list_items(window))


def back(emu):
    emu.send("key escape")
    emu.wait_frames(6)


def wizard_page(emu):
    return emu.query_state()["state"]["setupWizard"]["page"]


def go_to(emu, page):
    # Test mode skips the short first-run screen that leads here.
    emu.send("mobile_screen setup")
    emu.wait_frames(6)
    for _ in range(12):
        if wizard_page(emu) == page:
            return
        click(emu, WIZARD, "Next")
    pytest.fail(f"Page {page} not reached")


@pytest.mark.parametrize("emu", ["first run"], indirect=True)
@pytest.mark.parametrize("page, button", [
    (10, "Scan for Firmware..."), (2, "Add Folder")])
def test_setup_folder_browser_returns_to_its_page(emu, files, tmp_path, page, button):
    go_to(emu, page)
    for leave in (lambda: back(emu), lambda: click(emu, BROWSER, "<")):
        click(emu, WIZARD, button)
        assert shown(emu, BROWSER) and not shown(emu, PICKER)
        leave()
        assert not shown(emu, BROWSER) and shown(emu, WIZARD)
        assert wizard_page(emu) == page

    click(emu, WIZARD, button)
    click(emu, BROWSER, "Select This Folder")
    wait_for(emu, lambda: shown(emu, WIZARD))
    assert wizard_page(emu) == page
    if page == 2:
        settings = tmp_path / "config/altirra/settings.ini"
        wait_for(emu, lambda: f'"Source0.Path" = "{files.as_posix()}"'
                 in settings.read_text())

    # The folder mode ends with the browser.
    emu.send("mobile_screen files")
    emu.wait_frames(6)
    assert shown(emu, BROWSER)
    assert not emu.find_item(BROWSER, "Select This Folder")


@pytest.mark.parametrize("emu", ["first run"], indirect=True)
def test_folder_mode_ends_when_another_screen_opens(emu):
    go_to(emu, 10)
    click(emu, WIZARD, "Scan for Firmware...")
    assert emu.find_item(BROWSER, "Select This Folder")
    emu.send("mobile_screen browser")
    emu.wait_frames(6)
    emu.send("mobile_screen files")
    emu.wait_frames(6)
    assert shown(emu, BROWSER)
    assert not emu.find_item(BROWSER, "Select This Folder")


def picker_window(emu):
    return next((window for window in emu.query_state()["state"]["windows"]
                 if PICKER in window["name"] and "/" not in window["name"]), None)


@pytest.mark.parametrize("size", [SIZE, (640, 300)])
def test_open_picker_fills_the_screen(emu, files, size):
    emu.send("set_window_size %d %d" % size)
    emu.wait_frames(4)
    # Gaming Mode uses this picker without forcing the built-in one.
    emu.open_dialog("DiskExplorer")
    wait_for(emu, lambda: shown(emu, PICKER))
    window = picker_window(emu)
    assert (window["w"], window["h"]) == size
    for label in ("Cancel", "Open"):
        button = emu.find_item(PICKER, label)
        assert button["h"] >= 44
        assert button["y"] + button["h"] <= size[1]

    back(emu)
    wait_for(emu, lambda: not shown(emu, PICKER))
    assert not emu.get_dialog_state("DiskExplorer")
    # Nothing is left waiting: it opens again.
    emu.open_dialog("DiskExplorer")
    wait_for(emu, lambda: shown(emu, PICKER))
    click(emu, PICKER, "Cancel")
    wait_for(emu, lambda: not shown(emu, PICKER))


def test_open_picker_browses_folders_and_opens_a_selection(emu, files):
    emu.open_dialog("DiskExplorer")
    wait_for(emu, lambda: shown(emu, PICKER))
    click(emu, PICKER, "[DIR] inner")
    assert not emu.find_item(PICKER, "one.atr")
    click(emu, PICKER, "Up")
    # This request accepts several files, so a tap selects.
    click(emu, PICKER, "one.atr")
    click(emu, PICKER, "Open")
    wait_for(emu, lambda: not shown(emu, PICKER))
    assert emu.get_dialog_state("DiskExplorer")


def test_single_file_picker_opens_on_tap(emu, files):
    emu.send("run_command File.BootImage")
    wait_for(emu, lambda: shown(emu, PICKER))
    click(emu, PICKER, "one.atr")
    wait_for(emu, lambda: not shown(emu, PICKER))


def test_save_picker_asks_before_replacing(emu, files):
    existing = files / "frame.png"
    existing.write_bytes(b"old")
    emu.send("run_command Edit.SaveFrame")
    wait_for(emu, lambda: shown(emu, PICKER))
    click(emu, PICKER, "##filename")
    emu.send("send_text frame.png")
    emu.wait_frames(3)
    click(emu, PICKER, "Save")
    click(emu, PICKER, "Keep editing")
    assert emu.find_item(PICKER, "Save")
    assert existing.read_bytes() == b"old"
    click(emu, PICKER, "Save")
    back(emu)
    assert emu.find_item(PICKER, "Save")
    click(emu, PICKER, "Save")
    click(emu, PICKER, "Replace")
    wait_for(emu, lambda: not shown(emu, PICKER))
