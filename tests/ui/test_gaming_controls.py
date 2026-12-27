"""Exercise Gaming Mode layout and real SDL navigation and touch events."""
import json
import struct
import time
from pathlib import Path

import pytest

from .harness import AltirraTestHarness


@pytest.fixture
def emu(request, monkeypatch, tmp_path):
    games = tmp_path / "games"
    games.mkdir()
    for index in range(30):
        # Write the game number to $4000, then loop.
        (games / f"Test Game {index:02d}.xex").write_bytes(
            struct.pack("<HHH8BHHH", 0xFFFF, 0x2000, 0x2007,
                        0xA9, index, 0x8D, 0x00, 0x40, 0x4C, 0x05, 0x20,
                        0x02E0, 0x02E1, 0x2000))
    config = tmp_path / "config"
    profile = config / "altirra"
    profile.mkdir(parents=True)
    first_game = games / "Test Game 00.xex"
    (profile / "gamelibrary.json").write_text(json.dumps({
        "version": 3,
        "games": [{
            "displayName": "Test Game 00",
            "variants": [{"path": str(first_game), "type": "xex",
                          "fileSize": first_game.stat().st_size}],
            "meta": {"status": "useredited", "title": "Test Game 00",
                     "description": "Bring the cargo back to the station. " * 60},
        }],
    }))
    idle_pref = ('"AutoHideTouchOverlay" = 0\n'
                 if getattr(request, "param", None) is False else "")
    style = {"dpad8": 1, "dpad4": 2}.get(getattr(request, "param", None), 0)
    (profile / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
        '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n'
        f'"JoystickStyle" = {style}\n'
        f'"ShowTouchControls" = 1\n{idle_pref}'
        f'"FileBrowserDir" = "{games.as_posix()}"\n'
        '"AutoRestoreOnStart" = 1\n'
        '[User\\AltirraSDL\\GameLibrary]\n'
        f'"SourceCount" = 1\n"Source0.Path" = "{games.as_posix()}"\n'
        '"ListSize" = 2\n'
        '[User\\AltirraSDL\\Metadata]\n"FirstRunNudgeShown" = 1\n'
    )
    monkeypatch.setenv("XDG_CONFIG_HOME", str(config))
    monkeypatch.setenv("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")
    mode = "desktop" if getattr(request, "param", None) == "desktop" else "gaming"
    with AltirraTestHarness(executable=request.config.getoption("--emu-path"),
                            startup_timeout=25, timeout=20,
                            extra_args=["--ui-mode", mode]) as harness:
        harness.close_dialog("SetupWizard")
        harness.send("set_window_size 1280 720")
        if mode == "gaming":
            harness.send("mobile_screen browser")
        harness.send("physical_focus gained")
        yield harness


def mobile(emu):
    return emu.query_state()["state"]["mobile"]


def wait_for(emu, condition, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        emu.wait_frames(2)
    assert condition()


def pane(emu, name):
    return next((window for window in emu.query_state()["state"]["windows"]
                 if name in window["name"]), None)


@pytest.mark.parametrize("key", ["AC Back", "Escape", "Backspace", "controller"])
def test_library_back_keeps_exit_confirmation_open(emu, key):
    emu.send("mobile_exit_confirm on_back")
    controller = None
    if key == "controller":
        controller = emu.send("virtual_controller attach gamepad")["index"]
        emu.wait_frames(4)

    def back(pressed):
        if controller is not None:
            emu.send(f"virtual_controller button {controller} 1 {int(pressed)}")
        else:
            emu.send(f"physical_key {'down' if pressed else 'up'} {key}")
        emu.wait_frames(4)

    try:
        back(True)
        assert emu.find_item("##MobileConfirm", "Cancel")
        back(False)
        assert emu.find_item("##MobileConfirm", "Confirm")
        back(True)
        back(False)
        assert not emu.find_item("##MobileConfirm", "Cancel")
        assert pane(emu, "##GameBrowser")

        back(True)
        back(False)
        emu.click("##MobileConfirm", "Cancel")
        emu.wait_frames(4)
        assert not emu.find_item("##MobileConfirm", "Cancel")
        assert pane(emu, "##GameBrowser")

        if key == "AC Back":
            back(True)
            back(False)
            emu.click("##MobileConfirm", "Confirm")
            assert emu._proc.wait(timeout=5) == 0
    finally:
        if controller is not None:
            emu.send(f"virtual_controller detach {controller}")


@pytest.mark.parametrize("screen,window", [
    ("browser", "##GameBrowser"),
    ("menu", "##MobileMenu"),
    ("settings", "##MobileSettings"),
    ("files", "##FileBrowser"),
])
def test_gamepad_screen_opens_with_visible_focus(emu, screen, window):
    controller = emu.send("virtual_controller attach gamepad")["index"]
    try:
        emu.send(f"mobile_screen {screen}")

        def focus_is_visible():
            state = mobile(emu)
            return state["navCursorVisible"] and any(
                item["id"] == state["navFocusId"]
                for item in emu.list_items(window) if not item.get("disabled")
            )

        wait_for(emu, focus_is_visible)
    finally:
        emu.send(f"virtual_controller detach {controller}")


def test_file_browser_lists_5200_cartridges(emu, tmp_path):
    games = tmp_path / "games"
    for name in ("Test Cartridge.A52", "Test Cartridge.hyb", "Unrelated.txt"):
        (games / name).touch()

    emu.send("mobile_screen files")
    wait_for(emu, lambda: pane(emu, "##FileBrowser"))
    names = {item["label"].strip() for item in emu.list_items() if item.get("label")}
    assert {"Test Cartridge.A52", "Test Cartridge.hyb"} <= names
    assert "Unrelated.txt" not in names


@pytest.mark.parametrize("emu, compact", [
    ("gaming", False), ("gaming", True), ("desktop", False),
], indirect=["emu"])
def test_gamepad_can_navigate_program_error(emu, tmp_path, request, compact):
    # Boot a program that jams the 6502, then use recovery to warm reset.
    image = tmp_path / "jam.xex"
    image.write_bytes(struct.pack("<HHHBHHH", 0xFFFF, 0x2000, 0x2000,
                                  0x02, 0x02E0, 0x02E1, 0x2000))
    pad = emu.send("virtual_controller attach gamepad")["index"]
    gaming = request.node.callspec.params["emu"] == "gaming"
    if gaming:
        emu.send("mobile_screen none")
    if compact:
        emu.send("set_window_size 480 260")
    emu.send(f"boot_image {image}")
    emu.resume()
    dialog = "##GamingEmuError" if gaming else "Program Error"

    def focused(label):
        item = emu.find_item(dialog, label)
        state = mobile(emu)
        return item and state["navFocusId"] == item["id"] and state["navCursorVisible"]

    def press(control, code, value=1):
        emu.send(f"virtual_controller {control} {pad} {code} {value}")
        emu.wait_frames(1)
        emu.send(f"virtual_controller {control} {pad} {code} 0")
        emu.wait_frames(3)

    wait_for(emu, lambda: focused("Pause"))
    if compact:
        def pause_is_visible():
            item = emu.find_item(dialog, "Pause")
            window = pane(emu, dialog)
            return item and window and item["y"] + item["h"] <= window["y"] + window["h"]

        wait_for(emu, pause_is_visible)
        press("button", 0)
        wait_for(emu, lambda: not emu.find_item(dialog, "Pause"))
        return

    if gaming:
        press("button", 13)
        assert focused("Debug")
        press("button", 14)
        assert focused("Pause")
        press("axis", 1, -32768)
        assert focused("Warm Reset")
    else:
        press("axis", 0, -32768)
        assert focused("Restart")
        press("button", 13)
        assert focused("Warm Reset")

    press("button", 11)
    focus_id = mobile(emu)["navFocusId"]
    option = next((item for item in emu.list_items(dialog)
                   if item["type"] == "checkbox" and item["id"] == focus_id), None)
    assert option
    press("button", 0)
    assert emu.find_item(dialog, option["label"])["checked"] != option["checked"]
    for _ in range(8):
        if focused("Warm Reset") or focused("Restart"):
            break
        if focused("Debug"):
            press("button", 14)
        else:
            press("button", 12)
    assert focused("Warm Reset") or focused("Restart")
    press("button", 0)
    wait_for(emu, lambda: not emu.find_item(dialog, "Warm Reset"))



def test_gamepad_can_cancel_confirmation_without_moving_focus(emu):
    controller = emu.send("virtual_controller attach gamepad")["index"]
    try:
        emu.wait_frames(4)
        emu.send("mobile_exit_confirm")

        def cancel_is_focused():
            cancel = emu.find_item("##MobileConfirm", "Cancel")
            state = mobile(emu)
            return (cancel and state["navFocusId"] == cancel["id"]
                    and state["navCursorVisible"])

        wait_for(emu, cancel_is_focused)
        emu.send(f"virtual_controller button {controller} 0 1")
        emu.wait_frames(3)
        emu.send(f"virtual_controller button {controller} 0 0")
        wait_for(emu, lambda: not emu.find_item("##MobileConfirm", "Cancel"))
        assert pane(emu, "##GameBrowser")
    finally:
        emu.send(f"virtual_controller detach {controller}")


@pytest.mark.parametrize("paused", [True, False])
def test_library_back_restores_game_pause_state(emu, paused):
    wait_for(emu, lambda: emu.find_item("##gamePreview_", "Play##preview"))
    emu.click("##gamePreview_", "Play##preview")
    wait_for(emu, lambda: mobile(emu)["gameLoaded"])
    if paused:
        emu.pause()

    emu.send("physical_key down Escape")
    emu.send("physical_key up Escape")
    wait_for(emu, lambda: emu.find_item("##MobileMenu", "Game Library"))
    emu.click("##MobileMenu", "Game Library")
    wait_for(emu, lambda: pane(emu, "##GameBrowser"))
    assert emu.get_sim_state()["paused"]

    emu.send("physical_key down AC Back")
    emu.send("physical_key up AC Back")
    wait_for(emu, lambda: mobile(emu)["currentScreen"] == 0)
    assert emu.get_sim_state()["paused"] is paused


@pytest.mark.parametrize("cache_name", ["gamelibrary.json", "gamelibrary.json.bak"])
def test_library_cache_loads_tagged_filename(request, monkeypatch, tmp_path, cache_name):
    profile = tmp_path / "altirra"
    profile.mkdir()
    game = tmp_path / "Tagged Game (PAL, v2).xex"
    game.write_bytes(b"\xff\xff\x00\x20\x02\x20\x4c\x00\x20")
    style = {"dpad8": 1, "dpad4": 2}.get(getattr(request, "param", None), 0)
    (profile / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
        '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n'
        '[User\\AltirraSDL\\GameLibrary]\n"SourceCount" = 1\n'
        f'"Source0.Path" = "{game.as_posix()}"\n"Source0.IsFile" = 1\n'
        '[User\\AltirraSDL\\Metadata]\n"FirstRunNudgeShown" = 1\n'
    )
    (profile / cache_name).write_text(json.dumps({
        "version": 3,
        "games": [{
            "displayName": "Tagged Game",
            "playCount": 7,
            "meta": {"status": "useredited", "title": "Saved Game Title"},
            "variants": [{"path": str(game), "type": "executable",
                          "fileSize": game.stat().st_size}],
        }],
    }))
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))

    with AltirraTestHarness(executable=request.config.getoption("--emu-path"),
                            extra_args=["--ui-mode", "gaming"]) as harness:
        harness.send("mobile_screen browser")
        wait_for(harness, lambda: harness.find_item("##gamePreview_", "Play##preview"))
        harness.click("##gamePreview_", "Play##preview")
        wait_for(harness, lambda: mobile(harness)["gameLoaded"])
        cache = json.loads((profile / "gamelibrary.json").read_text())
        assert cache["games"][0]["playCount"] == 8
        assert cache["games"][0]["meta"]["title"] == "Saved Game Title"


@pytest.mark.parametrize("continue_game", [False, True])
def test_missing_library_game_can_be_kept_or_removed(emu, tmp_path, continue_game):
    profile = tmp_path / "config" / "altirra"
    game = tmp_path / "games" / "Test Game 00.xex"
    wait_for(emu, lambda: emu.find_item("##gamePreview_", "Play##preview"))
    if continue_game:
        emu.click("##gamePreview_", "Play##preview")
        wait_for(emu, lambda: mobile(emu)["gameLoaded"])
        assert emu.send("suspend_state save")["ok"]
        checkpoint = Path(emu.send("suspend_state path")["path"])
        emu.send("mobile_screen browser")
    game.unlink()

    for action in ("Keep in Library", "Remove from Library"):
        if continue_game and action == "Keep in Library":
            wait_for(emu, lambda: emu.find_item("##gamePreview_", "Continue"))
            emu.click("##gamePreview_", "Continue")
        elif continue_game:
            # Removing the entry should clear the startup selection while
            # keeping the checkpoint.
            assert not emu.send("suspend_state restore")["restored"]
        else:
            emu.click("##gamePreview_", "Play##preview")
        wait_for(emu, lambda: emu.find_item("Game file unavailable", action))
        emu.click("Game file unavailable", action)
        wait_for(emu, lambda: not emu.find_item("Game file unavailable", action))
        cache = json.loads((profile / "gamelibrary.json").read_text())
        paths = {v["path"] for e in cache["games"] for v in e["variants"]}
        assert (str(game) in paths) == (action == "Keep in Library")
        if not continue_game:
            assert not mobile(emu)["gameLoaded"]

    if continue_game:
        assert checkpoint.is_file()
        assert emu.send("suspend_state save")["ok"]
        assert not emu.send("suspend_state restore")["restored"]
        emu.wait_frames(4)
        assert not emu.find_item("Game file unavailable", "Remove from Library")
        assert not emu.find_item("##MobileInfo", "OK")


def test_failed_library_boot_does_not_count_as_played(emu, tmp_path):
    profile = tmp_path / "config" / "altirra"
    game = tmp_path / "games" / "Test Game 00.xex"
    wait_for(emu, lambda: emu.find_item("##gamePreview_", "Play##preview"))
    game.write_bytes(b"")

    emu.click("##gamePreview_", "Play##preview")
    emu.wait_frames(10)
    assert not mobile(emu)["gameLoaded"]
    assert emu.find_item("##MobileInfo", "OK")
    emu.click("##MobileInfo", "OK")
    emu.wait_frames(4)
    assert pane(emu, "##GameBrowser")
    cache = json.loads((profile / "gamelibrary.json").read_text())
    entry = next(e for e in cache["games"]
                 if any(v["path"] == str(game) for v in e["variants"]))
    assert entry["playCount"] == 0


@pytest.mark.parametrize("width,height",
                         [(1280, 720), (640, 360), (480, 260), (480, 854)])
def test_details_split_full_safe_area(emu, width, height):
    emu.send(f"set_window_size {width} {height}")
    emu.pause()
    wait_for(emu, lambda: (browser := pane(emu, "##GameBrowser"))
             and (browser["w"], browser["h"]) == (width, height)
             and pane(emu, "##gamePreview_"))
    browser = pane(emu, "##GameBrowser")
    library = pane(emu, "##Library_")
    game_list = pane(emu, "##GameList_")
    details = pane(emu, "##gamePreview_")
    body = pane(emu, "##previewBody_")
    assert library and game_list and details and body
    assert pane(emu, "##StatusOverlay") is None
    assert body["h"] >= 60
    assert library["y"] + library["h"] - game_list["y"] >= 48
    play = emu.find_item("##gamePreview_", "Play##preview")
    assert play and play["w"] >= details["w"] * 0.40
    if width > height:
        assert library["y"] == details["y"]
        assert abs(details["w"] - browser["w"] // 2) <= 14
        assert details["h"] >= browser["h"] - 22
    else:
        assert library["x"] == details["x"]
        assert abs(details["h"] - browser["h"] // 2) <= 14
        assert details["w"] >= browser["w"] - 22


def test_short_landscape_library_overflow(emu):
    emu.send("set_window_size 480 260")
    wait_for(emu, lambda: emu.find_item("##Library_", "More##libraryActions"))
    game_list = pane(emu, "##GameList_")
    tile = emu.find_item("##GameList", "##tile_0")
    assert tile["y"] + tile["h"] <= game_list["y"] + game_list["h"]
    assert not emu.find_item("##Library_", "Boot Game")
    assert not emu.find_item("##Library_", "Settings##chrome")

    # Controller Back belongs to the popup and keeps the browser open.
    controller = emu.send("virtual_controller attach gamepad")["index"]
    emu.click("##Library_", "More##libraryActions")
    wait_for(emu, lambda: emu.find_item("##Popup_", "Boot Game"))
    emu.send(f"virtual_controller button {controller} 1 1")
    emu.wait_frames(3)
    emu.send(f"virtual_controller button {controller} 1 0")
    wait_for(emu, lambda: not emu.find_item("##Popup_", "Boot Game"))
    assert pane(emu, "##GameBrowser")
    emu.send(f"virtual_controller detach {controller}")

    # A swipe can reach actions near the end without activating a row.
    emu.click("##Library_", "More##libraryActions")
    wait_for(emu, lambda: emu.find_item("##Popup_", "Switch to List"))
    view = emu.find_item("##Popup_", "Switch to List")
    x = (view["x"] + view["w"] / 2) / 480
    start_y = (view["y"] + view["h"] / 2) / 260
    for action, y in (("down", start_y), ("move", .18), ("up", .18)):
        emu.send(f"physical_touch {action} 1 {x} {y} ui")
        emu.wait_frames(4)
    assert pane(emu, "##GameBrowser")
    assert emu.find_item("##Popup_", "Exit Gaming Mode##chrome")

    # A rotated layout should discard the open popup and restore navigation.
    emu.send("set_window_size 360 780")
    wait_for(emu, lambda: not emu.find_item("##Popup_", "Exit Gaming Mode##chrome")
             and emu.find_item("##Library_", "Details##infopill"))
    emu.send("set_window_size 480 260")
    wait_for(emu, lambda: emu.find_item("##Library_", "More##libraryActions"))

    emu.click("##Library_", "More##libraryActions")
    wait_for(emu, lambda: emu.find_item("##Popup_", "Boot Game"))
    emu.click("##Popup_", "Boot Game")
    wait_for(emu, lambda: pane(emu, "##FileBrowser"))


def test_landscape_toolbar_fits_available_library_width(emu):
    def browser_item(label):
        return emu.find_item("##GameBrowser", label)

    emu.send("set_window_size 220 160")
    wait_for(emu, lambda: (browser := pane(emu, "##GameBrowser"))
             and browser["w"] == 220 and browser_item("More##libraryActions"))
    assert browser_item("More##libraryActions")["y"] == browser_item("Search##search")["y"]

    emu.send("set_window_size 960 360")
    wait_for(emu, lambda: pane(emu, "##Library_") and browser_item("Details##infopill")
             and browser_item("More##libraryActions"))
    assert browser_item("Boot Game")["y"] == browser_item("More##libraryActions")["y"]

    emu.click("##Library_", "More##libraryActions")
    wait_for(emu, lambda: emu.find_item("##Popup_", "Exit Gaming Mode##chrome"))
    assert not emu.find_item("##Popup_", "Boot Game")
    emu.send("set_window_size 1800 720")
    wait_for(emu, lambda: not browser_item("More##libraryActions")
             and not emu.find_item("##Popup_", "Exit Gaming Mode##chrome"))
    letter = browser_item("Letter: All##letterpill")
    wait_for(emu, lambda: mobile(emu)["navFocusId"] == letter["id"])
    assert browser_item("Boot Empty")["y"] == letter["y"]
    assert browser_item("Settings##chrome")["y"] == letter["y"]

    # Hiding Details uses the full window width for the toolbar.
    emu.send("set_window_size 960 360")
    wait_for(emu, lambda: browser_item("More##libraryActions"))
    emu.click("##Library_", "Details##infopill")
    wait_for(emu, lambda: not pane(emu, "##Library_") and browser_item("Boot Empty"))
    assert not browser_item("More##libraryActions")
    assert browser_item("Boot Empty")["y"] == browser_item("Search##search")["y"]


def test_library_preview_scrolls_art_and_synopsis_together(emu):
    width, height = 480, 260
    emu.send(f"set_window_size {width} {height}")
    wait_for(emu, lambda: (body := pane(emu, "##previewBody_")) and body["h"] < 200)
    body = pane(emu, "##previewBody_")
    art = emu.find_item("##previewBody_", "##artnext")
    play = emu.find_item("##gamePreview_", "Play##preview")
    assert art and play

    # Start the drag in the artwork, above the switch and the synopsis.
    x = (body["x"] + body["w"] / 2) / width
    y = (art["y"] - 8) / height
    emu.send(f"physical_touch down 1 {x} {y} ui")
    emu.wait_frames(3)
    emu.send(f"physical_touch move 1 {x} {y - 4 / height} ui")
    emu.wait_frames(3)
    assert emu.find_item("##previewBody_", "##artnext")["y"] == art["y"]

    emu.send(f"physical_touch move 1 {x} {(body['y'] + 4) / height} ui")
    emu.wait_frames(3)
    moved_art = emu.find_item("##previewBody_", "##artnext")
    assert moved_art and moved_art["y"] < art["y"] - 25
    emu.send(f"physical_touch up 1 {x} {(body['y'] + 4) / height} ui")
    emu.wait_frames(3)
    assert emu.find_item("##gamePreview_", "Play##preview")["y"] == play["y"]


def test_right_stick_scrolls_full_details_with_play_focused(emu):
    emu.send("set_window_size 480 260")
    wait_for(emu, lambda: emu.find_item("##gamePreview_", "Details##preview"))
    controller = emu.send("virtual_controller attach gamepad")["index"]
    emu.click("##gamePreview_", "Details##preview")
    wait_for(emu, lambda: emu.find_item("##detailsBody_", "##artnext"))
    play = emu.find_item("##GameDetails", "Play")
    wait_for(emu, lambda: mobile(emu)["navFocusId"] == play["id"])
    art = emu.find_item("##detailsBody_", "##artnext")
    body = pane(emu, "##detailsBody_")
    assert body["h"] >= 100

    emu.send(f"virtual_controller axis {controller} 3 32767")
    emu.wait_frames(10)
    emu.send(f"virtual_controller axis {controller} 3 0")
    emu.wait_frames(3)
    moved_art = emu.find_item("##detailsBody_", "##artnext")
    assert moved_art is None or moved_art["y"] < art["y"]
    assert mobile(emu)["navFocusId"] == play["id"]
    assert emu.find_item("##GameDetails", "Play")["y"] == play["y"]

    emu.send(f"virtual_controller axis {controller} 3 32767")
    emu.wait_frames(60)
    emu.send(f"virtual_controller axis {controller} 3 0")
    emu.wait_frames(3)
    remove = emu.find_item("##detailsBody_", "Remove from library")
    assert remove and body["y"] <= remove["y"]
    assert remove["y"] + remove["h"] <= body["y"] + body["h"]
    assert mobile(emu)["navFocusId"] == play["id"]
    emu.send(f"virtual_controller detach {controller}")

    # Back cancels the confirmation before it can leave Game Details.
    emu.click(remove["window"], "Remove from library")
    wait_for(emu, lambda: emu.find_item("##MobileConfirm", "Cancel"))
    emu.send("physical_key down AC Back")
    emu.send("physical_key up AC Back")
    wait_for(emu, lambda: not emu.find_item("##MobileConfirm", "Cancel"))
    assert pane(emu, "##GameDetails")
    emu.send("physical_key down AC Back")
    emu.send("physical_key up AC Back")
    wait_for(emu, lambda: pane(emu, "##GameBrowser"))


def test_controller_sticks_match_navigation_and_scrolling(emu):
    wait_for(emu, lambda: emu.find_item("##GameList", "##tile_1"))
    controller = emu.send("virtual_controller attach gamepad")["index"]
    emu.wait_frames(8)

    def input_event(control, code, value, frames=1):
        emu.send(f"virtual_controller {control} {controller} {code} {value}")
        emu.wait_frames(frames)
        emu.send(f"virtual_controller {control} {controller} {code} 0")
        emu.wait_frames(3)

    def focus(label):
        item = emu.find_item("##GameList", label)
        return item and mobile(emu)["navFocusId"] == item["id"]

    # SDL_gamepad.h defines down/right as 12/14 and LX/LY/RY as 0/1/3.
    emu.click("##GameBrowser", "Grid##view")
    emu.wait_frames(3)
    input_event("button", 12, 1)
    focus_id = mobile(emu)["navFocusId"]
    assert focus("##tile_0"), [item for item in emu.list_items() if item["id"] == focus_id]

    # A mouse click or a touch on the artwork switch must leave the list
    # ready for the next controller press.
    emu.click("##gamePreview_", "##artnext")
    emu.wait_frames(3)
    assert focus("##tile_0")
    input_event("axis", 0, 32767)
    assert focus("##tile_1")
    input_event("button", 14, 1)
    assert focus("##tile_2")
    input_event("axis", 0, 5000)
    assert focus("##tile_2")

    emu.click("##GameBrowser", "List##view")
    emu.wait_frames(3)
    input_event("axis", 1, 32767)
    assert focus("##game_0")
    input_event("axis", 1, 32767)
    assert focus("##game_1")
    first = emu.find_item("##GameList", "##game_1")
    assert first["h"] >= 96
    input_event("axis", 3, 15000, frames=6)
    assert mobile(emu)["navFocusId"] == first["id"]
    assert emu.find_item("##GameList", "##game_1")["y"] < first["y"]

    # Confirm returns to the focused row before it can launch off-screen.
    input_event("axis", 3, 32767, frames=22)
    list_top = pane(emu, "##GameList_")["y"]
    assert emu.find_item("##GameList", "##game_1")["y"] + first["h"] < list_top
    input_event("button", 0, 1)
    assert not mobile(emu)["gameLoaded"]
    assert emu.find_item("##GameList", "##game_1")["y"] >= list_top
    input_event("button", 0, 1)
    wait_for(emu, lambda: emu.send("mem_read 4000")["bytes"] == [1])
    emu.send(f"virtual_controller detach {controller}")


@pytest.mark.parametrize("use_controller", [False, True])
def test_keyboard_menu_parks_keyboard_through_settings(emu, use_controller):
    emu.send("set_window_size 1280 900")
    emu.send("mobile_hamburger")
    window = "##VirtualKeyboardMobile"

    def click(window, label):
        wait_for(emu, lambda: emu.find_item(window, label))
        assert emu.click(window, label)["ok"]

    click("##MobileMenu", "Keyboard: OFF")
    wait_for(emu, lambda: emu.find_item(window, "MENU"))
    emu.pause()
    if use_controller:
        pad = emu.send("virtual_controller attach gamepad")["index"]
        other_pad = emu.send("virtual_controller attach gamepad")["index"]

        def button(code, down, controller=pad):
            emu.send(f"virtual_controller button {controller} {code} {int(down)}")
            emu.wait_frames(3)

        emu.wait_frames(4)
        for direction in (11, 14):  # Up to the toolbar, then right to Menu.
            button(direction, True)
            button(direction, False)
        button(0, True)
        button(0, True, other_pad)
        button(0, False, other_pad)
        assert not pane(emu, "##MobileMenu")
        button(0, False)
    else:
        menu = emu.find_item(window, "MENU")
        x = (menu["x"] + menu["w"] * .5) / 1280
        y = (menu["y"] + menu["h"] * .5) / 900

        def touch(action):
            emu.send(f"physical_touch {action} 5 {x} {y}")
            emu.wait_frames(3)

        touch("down")
        assert not pane(emu, "##MobileMenu")
        touch("cancel")
        assert not pane(emu, "##MobileMenu")
        touch("down")
        touch("up")

    wait_for(emu, lambda: emu.find_item("##MobileMenu", "Keyboard: ON"))
    assert not pane(emu, window)
    click("##MobileMenu", "Settings")
    wait_for(emu, lambda: pane(emu, "##MobileSettings"))
    assert not pane(emu, window)
    click("##MobileSettings", "<")
    click("##MobileMenu", "Resume")
    wait_for(emu, lambda: emu.find_item(window, "MENU"))
    assert emu.get_sim_state()["paused"]

    # Explicit Close still dismisses the keyboard.
    click(window, "CLOSE")
    wait_for(emu, lambda: not pane(emu, window))


@pytest.mark.parametrize("emu", ["analog", "dpad8", "dpad4"], indirect=True)
def test_5200_touch_axes(emu, request):
    style = request.node.callspec.params["emu"]
    emu.send("run_command System.HardwareMode5200")
    emu.send("mobile_hamburger")
    emu.send("mobile_screen none")
    emu.wait_frames(6)
    # Redirect port 1 to the capture proxy to read actual controller output
    # without a cartridge, BIOS or a running POKEY scan.
    emu.send("netplay_input begin")

    def axes():
        state = emu.send("netplay_input poll")
        return tuple(state[f"capturedPot{i}"] >> 16 for i in range(2))

    def touch(action, x, y):
        emu.send(f"physical_touch {action} 1 {x/1280} {y/720}")
        emu.wait_frames(6)
        return axes()

    # The 5200 controller intentionally jitters large steps by one count.
    center = pytest.approx((114, 114), abs=1)
    try:
        if style == "analog":
            assert touch("down", 150, 500) == center
            assert touch("move", 155, 500) == center
            near, y = touch("move", 180, 500)
            far, _ = touch("move", 205, 500)
            assert 114 < near < far < 227 and y == 114
            assert touch("move", 300, 500) == pytest.approx((227, 114), abs=1)
            x, y = touch("move", 50, 400)
            assert 30 < x < 40 and 30 < y < 40
            assert touch("move", 150, 500) == center
            touch("move", 150, 600)
            assert touch("up", 150, 600) == center
        else:
            # At 1x scale the fixed pad is centered on (80, 640).
            expected = (227, 1 if style == "dpad8" else 114)
            assert touch("down", 140, 595) == pytest.approx(expected, abs=1)
            assert touch("up", 140, 595) == center
        touch("down", 240, 640)
        assert touch("move", 340, 640)[0] >= 226
        assert touch("cancel", 340, 640) == center
        touch("down", 120, 640)
        touch("move", 240, 640)
        emu.send("physical_focus lost")
        emu.wait_frames(6)
        assert axes() == center
    finally:
        emu.send("netplay_input end")


def test_5200_gamepad_retains_relative_mapping_after_touch(emu):
    pad = emu.send("virtual_controller attach gamepad")["index"]
    emu.send("run_command System.HardwareMode5200")
    emu.send("mobile_hamburger")
    emu.send("mobile_screen none")
    emu.resume()
    emu.wait_frames(6)
    emu.send("netplay_input begin")
    try:
        for action, x in (("down", .15), ("move", .04), ("up", .04)):
            emu.send(f"physical_touch {action} 1 {x} .8")
            emu.wait_frames(3)
        # SDL gamepad D-pad right uses the stock relative 5200 mapping.
        emu.send(f"virtual_controller button {pad} 14 1")
        emu.wait_frames(18)
        emu.send(f"virtual_controller button {pad} 14 0")
        emu.wait_frames(10)
        state = emu.send("netplay_input poll")
        assert state["capturedPot0"] >> 16 > 115
        assert state["capturedPot1"] >> 16 == 114
    finally:
        emu.send("netplay_input end")
        emu.send(f"virtual_controller detach {pad}")


def test_touch_overlay_reveals_by_zone_and_ignores_hidden_buttons(emu):
    emu.send("mobile_hamburger")
    emu.send("mobile_screen none")
    emu.wait_frames(6)

    def visibility():
        return mobile(emu)["touchOverlay"]

    def touch(action, finger, x, y):
        emu.send(f"physical_touch {action} {finger} {x} {y}")
        emu.wait_frames(2)

    hidden = dict(gameplay=False, console=False, menu=False)
    gameplay_only = dict(gameplay=True, console=False, menu=False)
    all_visible = dict(gameplay=True, console=True, menu=True)
    wait_for(emu, lambda: visibility() == hidden)
    touch("down", 1, .90, .82)
    assert visibility() == gameplay_only
    assert emu.send("mem_read D010")["bytes"] == [0]  # Fire is active on first touch.
    touch("move", 1, .88, .80)
    assert emu.send("mem_read D010")["bytes"] == [0]  # Still in the fire zone.
    touch("move", 1, .50, .68)
    assert emu.send("mem_read D010")["bytes"] == [1]
    touch("move", 1, .90, .82)
    assert emu.send("mem_read D010")["bytes"] == [0]
    touch("cancel", 1, .90, .82)
    assert emu.send("mem_read D010")["bytes"] == [1]

    # Reveal above the controls first, then open Menu with a separate tap.
    touch("down", 2, .97, .047)
    touch("up", 2, .97, .047)
    assert visibility() == all_visible
    assert mobile(emu)["currentScreen"] == 0
    touch("down", 3, .97, .047)
    touch("cancel", 3, .97, .047)
    assert mobile(emu)["currentScreen"] == 0
    touch("down", 4, .97, .047)
    touch("up", 4, .97, .047)
    assert mobile(emu)["currentScreen"] != 0


def test_touch_id_reuse_after_rotation(emu):
    emu.send("mobile_hamburger")
    emu.send("mobile_screen none")
    emu.wait_frames(6)
    emu.send("physical_touch down 1 .90 .82")
    emu.wait_frames(3)
    assert emu.send("mem_read D010")["bytes"] == [0]

    emu.send("set_window_size 540 900")
    emu.wait_frames(6)
    assert emu.send("mem_read D010")["bytes"] == [1]
    emu.send("physical_touch down 1 .90 .82")
    emu.wait_frames(3)
    assert emu.send("mem_read D010")["bytes"] == [0]
    emu.send("physical_touch up 1 .90 .82")
    emu.wait_frames(3)
    assert emu.send("mem_read D010")["bytes"] == [1]


@pytest.mark.parametrize("emu", [False], indirect=True)
def test_touch_overlay_respects_saved_idle_preference(emu):
    emu.send("mobile_hamburger")
    emu.send("mobile_screen none")
    wait_for(emu, lambda: not mobile(emu)["touchOverlay"]["console"])
    assert mobile(emu)["touchOverlay"] == dict(gameplay=True, console=False, menu=True)


@pytest.mark.parametrize("emu", [False], indirect=True)
@pytest.mark.parametrize("mode, count", [("Joy2B", 2), ("Joy2B+", 3)])
def test_combined_keyboard_and_joy2b(emu, tmp_path, mode, count):
    emu.send("set_window_size 800 1440")
    emu.send("mobile_screen settings")
    emu.wait_frames(6)
    window = "##MobileSettings"
    cats = [i for i in emu.list_items(window) if i["label"] == "##cat"]
    c = cats[4]
    emu.send(f"click_at {c['x'] + c['w']/2} {c['y'] + c['h']/2}")
    emu.wait_frames(5)
    assert mobile(emu)["fireButtons"] == 1
    for label in ("Keep Joystick with Keyboard", mode):
        assert emu.click(window, label)["ok"], [i["label"] for i in emu.list_items(window)]
        emu.wait_frames(5)
    emu.send("mobile_screen none")
    emu.boot_image(str(tmp_path / "games/Test Game 00.xex"))
    emu.resume()
    emu.wait_frames(90)
    emu.send("mobile_hamburger")
    emu.wait_frames(6)
    assert emu.click("##MobileMenu", "Keyboard: OFF")["ok"]
    window = "##VirtualKeyboardMobile"
    wait_for(emu, lambda: emu.find_item(window, "SPACE"))
    for w, h in ((800, 1440), (1440, 800)):
        emu.send(f"set_window_size {w} {h}")
        emu.wait_frames(8)
        m = mobile(emu)
        assert m["fireButtons"] == count
        key = emu.find_item(window, "SPACE")
        x, y = (key["x"] + key["w"]/2)/w, (key["y"] + key["h"]/2)/h
        if h > w:
            assert y < .4
        # The guest OS copies POT0 and POT1 to PADDL0 and PADDL1.
        idle = [0, 0 if count == 3 else 228]
        wait_for(emu, lambda: emu.mem_read(0x270, 2) == idle)

        def touch(action, finger, x, y):
            emu.send(f"physical_touch {action} {finger} {x} {y}")
            emu.wait_frames(6)
        touch("down", 10, .12, .86)
        touch("move", 10, .23, .86)
        for i, (l, t, r, b) in enumerate(m["fireRects"][:count]):
            touch("down", i+1, (l+r)/(2*w), (t+b)/(2*h))
        touch("down", 11, x, y)
        assert emu.mem_read(0xD300)[0] & 8 == 0  # stick right
        assert emu.mem_read(0xD010) == [0]  # primary trigger
        assert emu.send("netplay_input status")["rawMask"] == 1 << 0x21
        wait_for(emu, lambda: emu.mem_read(0x270, 2) == [228, 228])
        touch("cancel", 2, 0, 0)
        wait_for(emu, lambda: emu.mem_read(0x270, 2) == [0, 228])
        assert emu.mem_read(0xD010) == [0]
        emu.send("physical_focus lost")
        emu.wait_frames(6)
        emu.send("physical_focus gained")
        emu.wait_frames(6)
        assert emu.mem_read(0xD300)[0] & 15 == 15
        assert emu.mem_read(0xD010) == [1]
        assert emu.send("netplay_input status")["rawMask"] == 0
        wait_for(emu, lambda: emu.mem_read(0x270, 2) == idle)
