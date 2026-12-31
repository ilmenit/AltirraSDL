"""Gaming Mode draws status and utility dialogs as full-screen touch pages."""
import pytest

from .harness import AltirraTestHarness

SIZES = [(430, 800), (800, 360)]


@pytest.fixture
def launch(request, tmp_path, monkeypatch):
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path / "config"))
    monkeypatch.setenv("SDL_VIDEODRIVER", "dummy")
    monkeypatch.setenv("SDL_AUDIODRIVER", "dummy")
    monkeypatch.setenv("ALTIRRA_DISPLAY_BACKEND", "sdlrenderer")
    config = tmp_path / "config" / "altirra"
    config.mkdir(parents=True)
    (config / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
        '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n')
    children = []

    def start(mode="gaming", crash=None):
        if crash:
            (config / "last_crash.txt").write_text(crash)
        emu = AltirraTestHarness(
            executable=request.config.getoption("--emu-path"),
            extra_args=["--ui-mode", mode])
        emu.start()
        children.append(emu)
        emu.send("file_dialog_builtin on")
        emu.wait_frames(6)
        return emu

    yield start
    for emu in reversed(children):
        emu.stop()


def pane(emu, name):
    return next((w for w in emu.query_state()["state"]["windows"]
                 if w["name"].startswith(name) and w.get("visible", True)
                 and "/" not in w["name"]), None)


def shown(emu, title):
    return any(i["window"].startswith(title) for i in emu.list_items())


def press(emu, key):
    emu.send(f"physical_key down {key}")
    emu.wait_frames(4)
    emu.send(f"physical_key up {key}")
    emu.wait_frames(4)


def click(emu, title, label):
    item = next(i for i in emu.list_items()
                if i["window"].startswith(title) and i["label"] == label)
    emu.click(item["window"], label)
    emu.wait_frames(6)


def check_fills_screen(emu, title, labels):
    for width, height in SIZES:
        emu.send(f"set_window_size {width} {height}")
        emu.wait_frames(6)
        window = pane(emu, title)
        assert window
        assert (window["x"], window["y"]) == (0, 0)
        assert (window["w"], window["h"]) == (width, height)
        items = {i["label"]: i for i in emu.list_items()
                 if i["window"].startswith(title)}
        for label in labels:
            item = items[label]
            assert item["h"] >= 44
            assert 0 <= item["x"] and item["x"] + item["w"] <= width
            assert 0 <= item["y"] and item["y"] + item["h"] <= height


def open_debug_log(emu):
    # Tall enough to show every settings row without scrolling.
    emu.send("set_window_size 800 2000")
    emu.send("mobile_screen settings")
    emu.wait_frames(6)
    # Category rows have no text label. Advanced is followed only by About.
    rows = [i for i in emu.list_items() if i["label"] == "##cat"]
    row = rows[-2]
    emu.send(f"click_at {row['x'] + row['w'] // 2} {row['y'] + row['h'] // 2}")
    emu.wait_frames(6)
    click(emu, "##MobileSettings", "Debug Log")


OPENERS = {
    "Open Image from URL": ("files", lambda e: e.send("open_url open invalid")),
    "Add to Game Library from URL": (
        "settings", lambda e: e.send("library_url show")),
}


@pytest.mark.parametrize("title", OPENERS)
@pytest.mark.parametrize("key", ["AC Back", "Escape", "Close"])
def test_url_screens(launch, title, key):
    screen, show = OPENERS[title]
    emu = launch()
    emu.send(f"mobile_screen {screen}")
    show(emu)
    emu.wait_frames(6)
    check_fills_screen(emu, title, ["Close"])
    if key == "Close":
        click(emu, title, key)
    else:
        press(emu, key)
    assert not shown(emu, title)
    # One press closes only the dialog, not the screen below.
    below = {"files": "##FileBrowser", "settings": "##MobileSettings"}[screen]
    assert shown(emu, below)
    show(emu)
    emu.wait_frames(6)
    assert shown(emu, title)


def test_folder_picker_returns_to_import(launch):
    title = "Add to Game Library from URL"
    emu = launch()
    emu.send("mobile_screen settings")
    emu.send("library_url show")
    emu.wait_frames(6)
    click(emu, title, "Choose Folder...")
    assert shown(emu, "Select Folder")
    emu.wait_frames(10)
    assert shown(emu, "Select Folder")
    assert not shown(emu, title)
    press(emu, "Escape")
    emu.wait_frames(6)
    assert not shown(emu, "Select Folder")
    assert shown(emu, title)


def test_message_is_usable_above_import(launch):
    """A popup must not block a page that opens while it is showing."""
    title = "Add to Game Library from URL"
    emu = launch()
    emu.send("mobile_screen settings")
    emu.send("library_url show")
    emu.wait_frames(6)
    click(emu, title, "Import help")
    assert shown(emu, "##MobileHelp")
    assert not shown(emu, title)


def test_debug_log(launch):
    title = "Debug Log"
    emu = launch()
    open_debug_log(emu)
    check_fills_screen(emu, title, ["Copy to clipboard", "Close", "Select text"])
    click(emu, title, "Select text")
    assert any(i["label"] == "##text" for i in emu.list_items())
    press(emu, "Escape")
    assert not shown(emu, title)
    assert shown(emu, "##MobileSettings")


def test_crash_report(launch):
    title = "Crash report"
    emu = launch(crash="".join(f"line {n}\n" for n in range(400)))
    check_fills_screen(emu, title, ["Copy to clipboard", "Close", "Select text"])
    # The library opens its exit prompt on Back; closing the report must not.
    press(emu, "AC Back")
    assert not shown(emu, title)
    assert not shown(emu, "##MobileConfirm")
    assert shown(emu, "##GameBrowser")


def test_desktop_windows_are_unchanged(launch):
    emu = launch("desktop")
    emu.send("set_window_size 1280 800")
    emu.send("library_url show")
    emu.wait_frames(6)
    window = pane(emu, "Add to Game Library from URL")
    assert window and window["w"] <= 620
    assert "##Mobile" not in window["name"]
