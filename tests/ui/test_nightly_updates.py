"""Exercise the Nightly dialog and startup preferences without external HTTP."""
import time

import pytest

from .harness import AltirraTestHarness

COMMIT = "a1" * 20
NEXT_COMMIT = "b2" * 20


@pytest.fixture
def start(request, tmp_path, monkeypatch):
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))
    monkeypatch.setenv("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")
    config = tmp_path / "altirra"
    config.mkdir()
    (config / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
        '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n')
    def launch(mode, commit, epoch=2_200_000_000, malformed=False, delay=0, install=False):
        manifest = (
            f"AltirraSDL-Nightly-1\n{commit} {epoch} 4.50.30 8192 {'3' * 64}\n"
            if not malformed else "Malformed record"
        )
        monkeypatch.setenv("ALTIRRA_NIGHTLY_TEST_MANIFEST", manifest)
        monkeypatch.setenv("ALTIRRA_NIGHTLY_TEST_CHECK_DELAY_MS", str(delay))
        if install:
            monkeypatch.setenv("ALTIRRA_NIGHTLY_TEST_INSTALL", "1")
        return AltirraTestHarness(executable=request.config.getoption("--emu-path"),
                                  extra_args=["--ui-mode", mode])
    return launch, config / "settings.ini"


def wait_for_item(emu, label, timeout=4, window="Nightly Updates"):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        item = emu.find_item(window, label)
        if item:
            return item
        emu.wait_frames(2)
    pytest.fail(f"{window} does not contain {label!r}")


STARTUP_CHECK = "##NightlyStartupCheck"
GAMING_UPDATE = "##NightlyUpdateScreen"


def assert_gaming_update_surface(emu, width, height):
    windows = emu.query_state()["state"]["windows"]
    surface = next(w for w in windows if w["name"] == GAMING_UPDATE)
    assert (surface["x"], surface["y"], surface["w"], surface["h"]) == (0, 0, width, height)
    assert not any(w["name"] == "Nightly Updates" for w in windows)


@pytest.mark.parametrize("update_available", [False, True])
def test_gaming_startup_check_fills_the_screen(start, update_available):
    launch, _ = start
    epoch = 2_200_000_000 if update_available else 1
    with launch("gaming", COMMIT, epoch=epoch, delay=2500) as emu:
        emu.send("set_window_size 320 640")
        emu.wait_frames(3)
        skip = wait_for_item(emu, "Continue without checking###continue", window=STARTUP_CHECK)
        windows = emu.query_state()["state"]["windows"]
        surface = next(w for w in windows if w["name"] == STARTUP_CHECK)
        assert (surface["x"], surface["y"], surface["w"], surface["h"]) == (0, 0, 320, 640)
        assert 0 < skip["y"] < skip["y"] + skip["h"] < 640
        assert not any(w["name"] == "Nightly Updates" for w in windows)
        assert not emu.find_item("##GameBrowser", "Boot Game")
        if update_available:
            wait_for_item(emu, "Skip this version", window=GAMING_UPDATE)
            assert_gaming_update_surface(emu, 320, 640)
            assert not emu.find_item(STARTUP_CHECK, "Continue without checking###continue")
            emu.click(GAMING_UPDATE, "Later")
        wait_for_item(emu, "Boot Game", window="##GameBrowser")


def press_gamepad(emu, controller, button):
    emu.send(f"virtual_controller button {controller} {button} 1")
    emu.wait_frames(3)
    emu.send(f"virtual_controller button {controller} {button} 0")
    emu.wait_frames(3)


def test_startup_continue_activates_without_moving_focus(start):
    launch, _ = start
    with launch("gaming", COMMIT, delay=2500) as emu:
        emu.send("physical_focus gained")
        controller = emu.send("virtual_controller attach gamepad")["index"]
        skip = wait_for_item(emu, "Continue without checking###continue", window=STARTUP_CHECK)
        emu.wait_frames(3)
        assert emu.query_state()["state"]["mobile"]["navFocusId"] == skip["id"]
        press_gamepad(emu, controller, 0)
        wait_for_item(emu, "Boot Game", window="##GameBrowser")
        assert not emu.find_item(GAMING_UPDATE, "Later")
        emu.send(f"virtual_controller detach {controller}")


@pytest.mark.parametrize("mode", ["gaming", "desktop"])
def test_update_safe_default_activates_without_moving_focus(start, mode):
    launch, config = start
    with launch(mode, COMMIT) as emu:
        emu.send("physical_focus gained")
        controller = emu.send("virtual_controller attach gamepad")["index"]
        screen = GAMING_UPDATE if mode == "gaming" else "Nightly Updates"
        later = wait_for_item(emu, "Later", window=screen)
        emu.wait_frames(3)
        assert emu.query_state()["state"]["mobile"]["navFocusId"] == later["id"]
        press_gamepad(emu, controller, 0)
        assert not emu.find_item(screen, "Later")
        emu.send(f"virtual_controller detach {controller}")
    assert '"Skipped commit"' not in config.read_text()


@pytest.mark.parametrize("mode", ["gaming", "desktop"])
def test_completed_download_preserves_a_still_visible_focus(start, mode):
    launch, _ = start
    with launch(mode, COMMIT, install=True) as emu:
        screen = GAMING_UPDATE if mode == "gaming" else "Nightly Updates"
        wait_for_item(emu, "Download update", window=screen)
        emu.click(screen, "Download update")
        wait_for_item(emu, "Cancel download", window=screen)
        preference = wait_for_item(emu, "Ask always", window=screen)
        emu.click(screen, "Ask always")
        emu.wait_frames(3)
        assert emu.query_state()["state"]["mobile"]["navFocusId"] == preference["id"]
        wait_for_item(emu, "Install and restart", window=screen)
        assert emu.query_state()["state"]["mobile"]["navFocusId"] == preference["id"]


def test_startup_timeout_offers_retry_and_continue_with_the_gamepad(start):
    launch, _ = start
    with launch("gaming", COMMIT, delay=9000) as emu:
        emu.send("set_window_size 480 260")
        emu.send("physical_focus gained")
        wait_for_item(emu, "Continue without checking###continue", window=STARTUP_CHECK)
        wait_for_item(emu, "Try again", timeout=7, window=STARTUP_CHECK)
        skip = wait_for_item(emu, "Continue without updating###continue", window=STARTUP_CHECK)
        assert skip["y"] + skip["h"] <= 260
        assert not emu.find_item("Nightly Updates", "Skip this version")

        emu.click(STARTUP_CHECK, "Try again")
        wait_for_item(emu, "Continue without checking###continue", window=STARTUP_CHECK)
        controller = emu.send("virtual_controller attach gamepad")["index"]
        emu.wait_frames(4)
        emu.send(f"virtual_controller button {controller} 1 1")  # B
        emu.wait_frames(3)
        emu.send(f"virtual_controller button {controller} 1 0")
        wait_for_item(emu, "Boot Game", window="##GameBrowser")
        assert not emu.find_item("##MobileConfirm", "Confirm")
        emu.send(f"virtual_controller detach {controller}")


@pytest.mark.parametrize("mode", ["gaming", "desktop"])
def test_skip_only_this_nightly(start, mode):
    launch, config = start
    window = GAMING_UPDATE if mode == "gaming" else "Nightly Updates"
    with launch(mode, COMMIT) as emu:
        wait_for_item(emu, "Skip this version", window=window)
        if mode == "desktop":
            assert not emu.find_item(GAMING_UPDATE, "Skip this version")
        emu.wait_frames(4)
        emu.click(window, "Skip this version")
        emu.wait_frames(8)
        assert not emu.find_item(window, "Skip this version")
    assert f'"Skipped commit" = "{COMMIT}"' in config.read_text()

    with launch(mode, COMMIT) as emu:
        emu.wait_frames(10)
        assert not emu.find_item(window, "Skip this version")
    with launch(mode, NEXT_COMMIT) as emu:
        wait_for_item(emu, "Skip this version", window=window)


def test_later_closes_dialog_and_never_persists(start):
    launch, config = start
    with launch("gaming", COMMIT) as emu:
        wait_for_item(emu, "Later", window=GAMING_UPDATE)
        emu.send("set_window_size 480 260")
        emu.wait_frames(5)
        later = wait_for_item(emu, "Later", window=GAMING_UPDATE)
        assert later["y"] + later["h"] <= 260
        emu.click(GAMING_UPDATE, "Later")
        emu.wait_frames(12)
        assert not emu.find_item(GAMING_UPDATE, "Later")

    with launch("desktop", COMMIT) as emu:
        emu.send("set_window_size 900 600")
        emu.wait_frames(6)
        wait_for_item(emu, "Never auto-update")
        emu.click("Nightly Updates", "Never auto-update")
        emu.wait_frames(4)
        emu.click("Nightly Updates", "Later")
    assert '"Preference" = 2' in config.read_text()

    with launch("desktop", NEXT_COMMIT) as emu:
        emu.wait_frames(8)
        assert not emu.find_item("Nightly Updates", "Later")
        emu.click("##MainMenuBar", "Help")
        emu.wait_frames(6)
        action = next(item for item in emu.list_items()
                      if item["label"] == "Check For Updates...")
        emu.click(action["window"], action["label"])
        wait_for_item(emu, "Always auto-update")
        emu.click("Nightly Updates", "Always auto-update")
        emu.wait_frames(4)
    assert '"Preference" = 1' in config.read_text()


def test_stored_update_error_stays_visible_at_startup(start):
    launch, config = start
    status = config.parent / "updates" / "result.txt"
    status.parent.mkdir()
    status.write_text("The Nightly installer could not finish.\n")
    with launch("gaming", COMMIT) as emu:
        wait_for_item(emu, "Close", window=GAMING_UPDATE)
        emu.wait_frames(5)
        assert emu.find_item(GAMING_UPDATE, "Close")
        assert not emu.find_item("##GameBrowser", "Boot Game")
        emu.click(GAMING_UPDATE, "Close")
        emu.wait_frames(5)
        assert not emu.find_item(GAMING_UPDATE, "Close")
        assert emu.find_item("##GameBrowser", "Boot Game")


def test_gaming_download_and_install_stay_full_screen(start):
    launch, _ = start
    with launch("gaming", COMMIT, install=True) as emu:
        emu.send("set_window_size 480 260")
        wait_for_item(emu, "Download update", window=GAMING_UPDATE)
        assert_gaming_update_surface(emu, 480, 260)
        emu.click(GAMING_UPDATE, "Download update")
        wait_for_item(emu, "Cancel download", window=GAMING_UPDATE)
        assert_gaming_update_surface(emu, 480, 260)
        later = wait_for_item(emu, "Later", window=GAMING_UPDATE)
        assert later["y"] + later["h"] <= 260
        assert not emu.find_item("##GameBrowser", "Boot Game")
        emu.click(GAMING_UPDATE, "Cancel download")
        wait_for_item(emu, "Check again", window=GAMING_UPDATE)
        emu.click(GAMING_UPDATE, "Check again")
        wait_for_item(emu, "Download update", window=GAMING_UPDATE)
        emu.click(GAMING_UPDATE, "Download update")
        wait_for_item(emu, "Install and restart", window=GAMING_UPDATE)
        assert_gaming_update_surface(emu, 480, 260)
        emu.click(GAMING_UPDATE, "Install and restart")
        emu.wait_frames(5)
        assert_gaming_update_surface(emu, 480, 260)
        assert not emu.find_item(GAMING_UPDATE, "Install and restart")
        assert not emu.find_item("##GameBrowser", "Boot Game")


SETTINGS = "##MobileSettings"


def open_app_updates(emu):
    emu.send("mobile_screen settings")
    wait_for_item(emu, "##cat", window=SETTINGS)
    emu.wait_frames(3)
    # Category cards draw their titles over unlabelled selectables.
    # App Updates is followed by Advanced and About.
    card = [item for item in emu.list_items(SETTINGS) if item["label"] == "##cat"][-3]
    emu.send(f"click_at {card['x'] + card['w'] / 2} {card['y'] + card['h'] / 2}")
    return wait_for_item(emu, "Check for updates now###checkUpdates", window=SETTINGS)


def test_gaming_manual_check_reports_on_the_settings_page(start):
    launch, _ = start
    with launch("gaming", COMMIT, epoch=1, delay=500) as emu:
        emu.send("set_window_size 800 1600")
        wait_for_item(emu, "Boot Game", window="##GameBrowser")
        check = open_app_updates(emu)
        emu.click(SETTINGS, check["label"])
        checking = wait_for_item(emu, "Checking...###checkUpdates", window=SETTINGS)
        assert checking["id"] == check["id"]  # Controller focus stays put.
        wait_for_item(emu, check["label"], window=SETTINGS)
        assert not emu.find_item(SETTINGS, "View update###viewUpdate")
        assert not emu.find_item(GAMING_UPDATE, "Done")
        emu.send("physical_key down AC Back")
        emu.wait_frames(3)
        emu.send("physical_key up AC Back")
        wait_for_item(emu, "##cat", window=SETTINGS)


def test_gaming_manual_check_finds_a_skipped_update_when_disabled(start):
    launch, config = start
    with config.open("a") as settings:
        settings.write('[User\\AltirraSDL\\Nightly Updates]\n"Preference" = 2\n'
                       f'"Skipped commit" = "{COMMIT}"\n')
    with launch("gaming", COMMIT) as emu:
        emu.send("set_window_size 800 1600")
        wait_for_item(emu, "Boot Game", window="##GameBrowser")
        assert not emu.find_item(GAMING_UPDATE, "Later")
        check = open_app_updates(emu)
        emu.click(SETTINGS, check["label"])
        wait_for_item(emu, "View update###viewUpdate", window=SETTINGS)
        assert not emu.find_item(GAMING_UPDATE, "Later")
        emu.click(SETTINGS, "View update###viewUpdate")
        wait_for_item(emu, "Skip this version", window=GAMING_UPDATE)
        assert_gaming_update_surface(emu, 800, 1600)
        emu.click(GAMING_UPDATE, "Later")
        wait_for_item(emu, "View update###viewUpdate", window=SETTINGS)
    assert '"Preference" = 2' in config.read_text()


def test_gaming_manual_check_shows_errors_on_the_settings_page(start):
    launch, config = start
    with config.open("a") as settings:
        settings.write('[User\\AltirraSDL\\Nightly Updates]\n"Preference" = 2\n')
    with launch("gaming", COMMIT, malformed=True) as emu:
        emu.send("set_window_size 800 1600")
        wait_for_item(emu, "Boot Game", window="##GameBrowser")
        check = open_app_updates(emu)
        emu.click(SETTINGS, check["label"])
        wait_for_item(emu, "Open Nightly downloads", window=SETTINGS)
        assert emu.find_item(SETTINGS, check["label"])
        assert not emu.find_item(GAMING_UPDATE, "Close")


def test_gaming_update_with_controller(start):
    launch, config = start
    with launch("gaming", COMMIT) as emu:
        emu.send("set_window_size 480 260")
        emu.send("physical_focus gained")
        later = wait_for_item(emu, "Later", window=GAMING_UPDATE)
        controller = emu.send("virtual_controller attach gamepad")["index"]

        emu.wait_frames(5)
        assert emu.query_state()["state"]["mobile"]["navFocusId"] == later["id"]
        skip = wait_for_item(emu, "Skip this version", window=GAMING_UPDATE)
        first = wait_for_item(emu, "Open Nightly downloads", window=GAMING_UPDATE)
        for _ in range(8):
            focus = emu.query_state()["state"]["mobile"]["navFocusId"]
            if focus == skip["id"]:
                break
            # Move into the scrollable choices, then down if focus
            # landed on the first action.
            press_gamepad(emu, controller, 12 if focus == first["id"] else 11)
        assert emu.query_state()["state"]["mobile"]["navFocusId"] == skip["id"]
        press_gamepad(emu, controller, 0)  # A confirms the selected action.
        assert not emu.find_item(GAMING_UPDATE, "Later")
        emu.send(f"virtual_controller detach {controller}")

    assert f'"Skipped commit" = "{COMMIT}"' in config.read_text()
    with launch("gaming", NEXT_COMMIT) as emu:
        wait_for_item(emu, "Later", window=GAMING_UPDATE)
        emu.send("mobile_exit_confirm on_back")
        controller = emu.send("virtual_controller attach gamepad")["index"]
        emu.wait_frames(5)
        press_gamepad(emu, controller, 1)  # B dismisses without skipping.
        assert not emu.find_item(GAMING_UPDATE, "Later")
        assert not emu.find_item("##MobileConfirm", "Confirm")
        emu.send(f"virtual_controller detach {controller}")
    assert f'"Skipped commit" = "{COMMIT}"' in config.read_text()


@pytest.mark.parametrize("malformed", [False, True])
def test_startup_ignores_older_or_invalid_metadata(start, malformed):
    launch, _ = start
    with launch("desktop", COMMIT, epoch=1, malformed=malformed) as emu:
        emu.wait_frames(10)
        assert not emu.find_item("Nightly Updates", "Later")
