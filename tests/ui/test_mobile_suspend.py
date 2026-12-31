"""Suspend checkpoints survive process loss and failed replacement."""
import json
import os
import struct
import sys
import time
import zipfile
from io import BytesIO
from pathlib import Path

import pytest

from .harness import AltirraTestHarness


@pytest.fixture
def suspend_environment(request, monkeypatch, tmp_path):
    if sys.platform != "darwin":
        monkeypatch.setenv("SDL_VIDEODRIVER", "dummy")
        monkeypatch.setenv("SDL_AUDIODRIVER", "dummy")
        monkeypatch.setenv("ALTIRRA_DISPLAY_BACKEND", "sdlrenderer")
    config = tmp_path / "config"
    config.mkdir()
    application_config = config / "altirra"
    application_config.mkdir()
    (application_config / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n'
        # Most tests restart the app to check what it restores.
        '[User\\AltirraSDL\\Mobile]\n"FirstRunComplete" = 1\n'
        '"AutoRestoreOnStart" = 1\n'
    )
    monkeypatch.setenv("XDG_CONFIG_HOME", str(config))
    # Write a game marker at $4000, then increment a counter at $4001-$4003
    # so the tests can distinguish checkpoints from the same play session.
    program = (b"\xa9\x5a\x8d\x00\x40"  # LDA #$5A / STA $4000
               b"\xee\x01\x40\xd0\xfb"  # INC $4001 / BNE $2005
               b"\xee\x02\x40\xd0\xf6"  # INC $4002 / BNE $2005
               b"\xee\x03\x40\x4c\x05\x20")  # INC $4003 / JMP $2005
    image = tmp_path / "resume-game.xex"
    image.write_bytes(b"\xff\xff" + struct.pack("<HH", 0x2000, 0x2000 + len(program) - 1)
                      + program + struct.pack("<HH", 0x02E0, 0x02E1)
                      + b"\x00\x20")
    return request.config.getoption("--emu-path"), image


def launch(executable):
    emu = AltirraTestHarness(executable=executable)
    emu.start()
    emu.close_dialog("SetupWizard")
    return emu


def boot_game(emu, image, marker=0x5A):
    emu.send("mobile_hamburger")  # marks a loaded Gaming Mode session
    emu.send("mobile_screen none")
    emu.send("boot_image " + str(image))
    emu.resume()
    wait_for_game(emu, marker)


def wait_for_game(emu, marker):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if emu.send("mem_read 4000")["bytes"] == [marker]:
            return
        emu.wait_frames(5)
    pytest.fail("XEX did not reach its checkpoint marker")


@pytest.mark.parametrize("paused", [False, True])
def test_executable_suspend_survives_process_loss(suspend_environment, paused):
    executable, image = suspend_environment
    first = launch(executable)
    try:
        boot_game(first, image)
        if paused:
            first.pause()
        first.send("suspend_state save")
        slot = Path(first.send("suspend_state path")["path"])
        assert slot.parent.name == "saves"
        assert slot.name.startswith("resume-game-")
        with zipfile.ZipFile(slot) as archive:
            assert archive.testzip() is None
        # Bypass every exit handler: only suspend-time persistence counts.
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    second = launch(executable)
    try:
        # A new process has no XEX mounted and no in-memory boot identity.
        second.send("mobile_screen browser")
        assert second.send("suspend_state restore")["restored"]
        assert second.send("mem_read 4000")["bytes"] == [0x5A]
        assert second.send("suspend_state path")["path"] == str(slot)
        state = second.query_state()["state"]
        assert state["mobile"]["gameLoaded"]
        assert state["mobile"]["currentScreen"] == 0
        assert state["sim"]["paused"] is paused
        assert state["sim"]["running"] is (not paused)
    finally:
        second.stop()


@pytest.mark.parametrize("archived", [False, True])
def test_deleted_source_skips_automatic_resume_and_keeps_checkpoint(suspend_environment, archived):
    executable, image = suspend_environment
    boot_path = image
    if archived:
        boot_path = image.with_suffix(".zip")
        with zipfile.ZipFile(boot_path, "w") as archive:
            archive.write(image, arcname=image.name)
    first = launch(executable)
    try:
        boot_game(first, boot_path)
        first.send("suspend_state save")
        slot = Path(first.send("suspend_state path")["path"])
        checkpoint = slot.read_bytes()
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    if archived:
        # Keep the archive but remove the selected member.
        with zipfile.ZipFile(boot_path, "w") as archive:
            archive.writestr("readme.txt", "No game remains in this archive.")
    else:
        image.unlink()
    second = launch(executable)
    try:
        second.send("mobile_screen browser")
        assert not second.send("suspend_state restore")["restored"]
        assert not second.query_state()["state"]["mobile"]["gameLoaded"]
        assert slot.read_bytes() == checkpoint
    finally:
        second.stop()


def test_failed_suspend_save_keeps_previous_checkpoint(suspend_environment):
    executable, image = suspend_environment
    emu = launch(executable)
    try:
        boot_game(emu, image)
        emu.pause()
        emu.send("suspend_state save")
        slot = Path(emu.send("suspend_state path")["path"])
        previous = slot.read_bytes()
        temporary = Path(str(slot).split(".resume-", 1)[0] + ".resume.tmp")
        temporary.mkdir()  # serialization cannot open this as a file
        assert not emu.send_raw("suspend_state save")["ok"]
        assert slot.read_bytes() == previous
        temporary.rmdir()
        # Replacement of an existing checkpoint also succeeds.
        emu.send("suspend_state save")
        assert not temporary.exists()
        with zipfile.ZipFile(emu.send("suspend_state path")["path"]) as archive:
            assert archive.testzip() is None
        assert emu.send("suspend_state restore")["restored"]
        assert emu.get_sim_state()["paused"]
    finally:
        emu.stop()


@pytest.mark.parametrize("paused", [False, True])
def test_background_foreground_preserves_run_state(suspend_environment, paused):
    executable, image = suspend_environment
    emu = launch(executable)
    try:
        boot_game(emu, image)
        if paused:
            emu.pause()
        emu.send("app_lifecycle background")
        deadline = time.monotonic() + 3
        while True:
            state = emu.query_state()["state"]
            if state["appSuspended"] or time.monotonic() >= deadline:
                break
            time.sleep(0.01)
        assert state["appSuspended"]
        tick = state["sim"]["emulationTick"]
        # Rendering intentionally stops, so wait_frames cannot be used here.
        time.sleep(0.3)
        assert emu.get_sim_state()["emulationTick"] == tick
        emu.send("app_lifecycle foreground")
        emu.wait_frames(5)
        state = emu.query_state()["state"]
        assert not state["appSuspended"]
        assert state["sim"]["paused"] is paused
        if paused:
            assert state["sim"]["emulationTick"] == tick
        else:
            assert state["sim"]["emulationTick"] > tick
    finally:
        emu.stop()


def test_library_play_time_excludes_paused_and_background_time(suspend_environment):
    executable, game = suspend_environment
    cache = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "gamelibrary.json"

    def play_time():
        return json.loads(cache.read_text())["games"][0].get("playTimeMs", 0)

    first = launch(executable)
    try:
        first.send("physical_focus gained")
        boot_game(first, game)
        time.sleep(0.35)
        first.pause()
        first.wait_frames(3)
        paused_time = play_time()
        assert paused_time >= 250
        first.send("suspend_state save")
        time.sleep(0.25)
        assert play_time() == paused_time

        first.resume()
        time.sleep(0.35)
        first.send("app_lifecycle background")
        deadline = time.monotonic() + 3
        while not first.query_state()["state"]["appSuspended"]:
            assert time.monotonic() < deadline
            time.sleep(0.01)
        suspended_time = play_time()
        assert suspended_time >= paused_time + 250
        time.sleep(0.25)
        assert play_time() == suspended_time
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    second = launch(executable)
    try:
        assert play_time() == suspended_time
        second.send("physical_focus gained")
        second.send("mobile_screen none")
        assert second.send("suspend_state restore")["restored"]
        second.resume()
        time.sleep(0.35)
        second.send("mobile_screen browser")
        second.wait_frames(3)
        menu_time = play_time()
        assert menu_time >= suspended_time + 250
        time.sleep(0.25)
        assert play_time() == menu_time
    finally:
        second.stop()


@pytest.mark.parametrize("paused", [False, True])
def test_suspend_drops_temporary_menu_pause(suspend_environment, paused):
    executable, image = suspend_environment
    emu = launch(executable)
    try:
        boot_game(emu, image)
        if paused:
            emu.pause()
        emu.send("physical_key down Escape")
        emu.send("physical_key up Escape")
        emu.wait_frames(2)
        assert emu.query_state()["state"]["mobile"]["currentScreen"] == 1
        assert emu.get_sim_state()["paused"]
        emu.send("suspend_state save")
        assert emu.send("suspend_state restore")["restored"]
        assert emu.query_state()["state"]["mobile"]["currentScreen"] == 0
        assert emu.get_sim_state()["paused"] is paused
    finally:
        emu.stop()

def test_start_fresh_retires_old_startup_game_but_preserves_continue(suspend_environment):
    executable, game_a = suspend_environment
    game_b = game_a.with_name("another-game.xex")
    game_b.write_bytes(game_a.read_bytes().replace(b"\xa9\x5a", b"\xa9\x6b"))
    first = launch(executable)
    try:
        boot_game(first, game_a)
        assert first.send("suspend_state save")["ok"]
        checkpoint_a = Path(first.send("suspend_state path")["path"])
        boot_game(first, game_b, marker=0x6B)
        assert checkpoint_a.exists()
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    second = launch(executable)
    try:
        second.send("mobile_screen browser")
        assert not second.send("suspend_state restore")["restored"]
        second.send(f"suspend_state continue {game_a}")
        second.wait_frames(5)
        assert second.send("mem_read 4000")["bytes"] == [0x5A]
    finally:
        second.stop()


def progress(emu):
    return emu.send("mem_read 4000 4")["bytes"]


@pytest.mark.parametrize("auto_save", [True, False])
def test_switching_games_controls_what_continue_loads(suspend_environment, auto_save):
    executable, game_a = suspend_environment
    game_b = game_a.with_name("another-game.xex")
    game_b.write_bytes(game_a.read_bytes().replace(b"\xa9\x5a", b"\xa9\x6b"))
    if not auto_save:
        ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
        ini.write_text(ini.read_text() + '"AutoSaveOnGameSwitch" = 0\n')

    emu = launch(executable)
    try:
        boot_game(emu, game_a)
        emu.pause()
        saved_a = progress(emu)
        emu.send("suspend_state save")
        emu.resume()
        emu.wait_frames(5)
        emu.pause()
        later_a = progress(emu)
        assert later_a != saved_a
        checkpoint = emu.send("suspend_state path")["path"]

        emu.send("mobile_screen browser")
        emu.wait_frames(5)
        assert emu.send("suspend_state path")["path"] == checkpoint
        resume = next(i for i in emu.list_items()
                      if i["label"] == "Resume current session")
        emu.click(resume["window"], resume["label"])
        emu.wait_frames(5)
        assert emu.query_state()["state"]["mobile"]["currentScreen"] == 0
        assert progress(emu) == later_a

        emu.send("mobile_screen browser")
        emu.send(f"boot_image {game_b}")
        wait_for_game(emu, 0x6B)
        emu.pause()
        latest_b = progress(emu)

        emu.send(f"suspend_state continue {game_a}")
        emu.wait_frames(5)
        assert progress(emu) == (later_a if auto_save else saved_a)
        if auto_save:
            emu.send(f"suspend_state continue {game_b}")
            emu.wait_frames(5)
            assert progress(emu) == latest_b
    finally:
        emu.stop()


def test_failed_switch_checkpoint_requires_confirmation(suspend_environment):
    executable, game_a = suspend_environment
    game_b = game_a.with_name("another-game.xex")
    game_b.write_bytes(game_a.read_bytes().replace(b"\xa9\x5a", b"\xa9\x6b"))
    emu = launch(executable)
    try:
        boot_game(emu, game_a)
        emu.pause()
        saved_a = progress(emu)
        emu.send("suspend_state save")
        slot = emu.send("suspend_state path")["path"]
        Path(slot.split(".resume-", 1)[0] + ".resume.tmp").mkdir()
        emu.resume()
        emu.wait_frames(5)
        emu.pause()
        live_a = progress(emu)
        assert live_a != saved_a

        emu.send("mobile_screen browser")
        for choice in ("Cancel", "Switch without saving"):
            emu.send(f"boot_image {game_b}")
            emu.wait_frames(5)
            button = next(i for i in emu.list_items()
                          if i["label"] == choice
                          and i["window"].startswith("Could not save checkpoint"))
            windows = emu.query_state()["state"]["windows"]
            dialog = next(w for w in windows if w["name"].startswith("Could not save checkpoint"))
            assert (dialog["x"], dialog["y"]) == (0, 0)
            assert not emu.find_item("##GameBrowser", "Boot Game")
            assert progress(emu) == live_a
            emu.click(button["window"], choice)
            if choice == "Cancel":
                emu.wait_frames(5)
                assert progress(emu) == live_a
            else:
                wait_for_game(emu, 0x6B)
        emu.send(f"suspend_state continue {game_a}")
        emu.wait_frames(5)
        assert progress(emu) == saved_a
    finally:
        emu.stop()


@pytest.mark.parametrize("choice", ["Save & exit", "Exit without saving"])
def test_exit_choice_controls_what_continue_loads(suspend_environment, choice):
    executable, image = suspend_environment
    with_save = choice == "Save & exit"
    first = launch(executable)
    try:
        boot_game(first, image)
        first.pause()
        previous = progress(first)
        first.send("suspend_state save")
        first.resume()
        first.wait_frames(5)
        first.pause()
        latest = progress(first)
        assert latest != previous
        first.send("mobile_exit_confirm")
        first.wait_frames(5)
        first.click("##MobileConfirm", choice)
        assert first._proc.wait(timeout=5) == 0
    finally:
        first.stop()

    second = launch(executable)
    try:
        second.send("mobile_screen browser")
        assert second.send("suspend_state restore")["restored"] is with_save
        second.send(f"suspend_state continue {image}")
        second.wait_frames(5)
        assert progress(second) == (latest if with_save else previous)
    finally:
        second.stop()


def test_discard_preserves_manual_save_and_checkpoint(suspend_environment):
    executable, image = suspend_environment
    emu = launch(executable)
    try:
        boot_game(emu, image)
        assert emu.send("suspend_state save")["ok"]
        automatic = Path(emu.send("suspend_state path")["path"])
        manual = Path(emu.send("suspend_state manual_path")["path"])
        assert manual != automatic
        emu.send("mobile_hamburger")
        emu.wait_frames(3)
        emu.click("##MobileMenu", "Quick Save State")
        emu.wait_frames(3)
        emu.click("##MobileConfirm", "Cancel")
        emu.wait_frames(3)
        assert emu.query_state()["state"]["mobile"]["currentScreen"] == 1
        assert not manual.exists()

        emu.click("##MobileMenu", "Quick Save State")
        emu.wait_frames(3)
        emu.click("##MobileConfirm", "Confirm")
        emu.wait_frames(3)
        with zipfile.ZipFile(manual) as archive:
            assert archive.testzip() is None
        original_manual = manual.read_bytes()
        assert emu.send("suspend_state save")["ok"]
        assert emu.send("suspend_state clear")["ok"]
        assert manual.read_bytes() == original_manual
        assert automatic.exists()
        assert not emu.send("suspend_state restore")["restored"]
        emu.send(f"suspend_state continue {image}")
        emu.wait_frames(5)
        assert emu.send("mem_read 4000")["bytes"] == [0x5A]
    finally:
        emu.stop()


def test_continue_remounts_its_disk_before_applying_state(suspend_environment):
    executable, image = suspend_environment
    disk_a = image.with_name("disk-a.xfd")
    disk_b = image.with_name("disk-b.xfd")
    disk_a.write_bytes(bytes(720 * 128))
    disk_b.write_bytes(b"\x01" + bytes(720 * 128 - 1))
    emu = launch(executable)
    try:
        emu.send("mobile_hamburger")
        emu.send("mobile_screen none")
        emu.send(f"boot_image {disk_a}")
        emu.wait_frames(10)
        state = emu.query_state()["state"]
        assert state["disks"][0]["path"] == str(disk_a)
        assert emu.send("suspend_state save")["ok"]
        emu.send(f"boot_image {disk_b}")
        emu.wait_frames(10)
        assert emu.query_state()["state"]["disks"][0]["path"] == str(disk_b)
        emu.send(f"suspend_state continue {disk_a}")
        emu.wait_frames(10)
        assert emu.query_state()["state"]["disks"][0]["path"] == str(disk_a)
    finally:
        emu.stop()

def test_library_startup_even_when_profile_restores_disk(suspend_environment):
    executable, image = suspend_environment
    disk = image.with_suffix(".xfd")
    disk.write_bytes(bytes(720 * 128))
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    settings = ini.read_text()
    ini.write_text(settings + '"AutoRestoreOnStart" = 0\n'
                   '[User\\AltirraSDL\\UI]\n"Mode" = 1\n')

    first = launch(executable)
    try:
        first.send(f"boot_image {disk}")
        first.wait_frames(10)
        assert first.query_state()["state"]["disks"][0]["path"] == str(disk)
        assert first.send("quit")["ok"]
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    second = launch(executable)
    try:
        state = second.query_state()["state"]
        assert state["disks"][0]["path"] == str(disk)
        assert not state["mobile"]["gameLoaded"]
        assert not state["sim"]["running"]
    finally:
        second.stop()

def test_library_variant_offers_continue_and_start_fresh(suspend_environment, monkeypatch):
    monkeypatch.setenv("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")
    executable, image = suspend_environment
    emu = launch(executable)
    try:
        boot_game(emu, image)
        emu.pause()
        saved = progress(emu)
        assert emu.send("suspend_state save")["ok"]
        checkpoint = Path(emu.send("suspend_state path")["path"])
        pad = emu.send("virtual_controller attach gamepad")["index"]
        emu.send("physical_focus gained")

        def press(control, code, value=1):
            emu.send(f"virtual_controller {control} {pad} {code} {value}")
            emu.wait_frames(3)
            emu.send(f"virtual_controller {control} {pad} {code} 0")
            emu.wait_frames(3)

        def assert_focused(label):
            item = next(i for i in emu.list_items() if i.get("label") == label)
            state = emu.query_state()["state"]["mobile"]
            assert state["navFocusId"] == item["id"]
            assert state["navCursorVisible"]

        for action in ("Back", "Start fresh", "Continue"):
            emu.send("set_window_size 1280 720")
            emu.send("mobile_screen browser")
            emu.wait_frames(5)
            item = next(i for i in emu.list_items() if i.get("label") == "##tile_0")
            emu.click(item["window"], item["label"])
            emu.wait_frames(3)
            emu.send("set_window_size 320 640")
            emu.wait_frames(3)
            items = emu.list_items()
            buttons = {i["label"]: i["window"] for i in items
                       if i["label"] in ("Continue", "Start fresh")}
            assert buttons.keys() == {"Continue", "Start fresh"}
            surface = next(w for w in emu.query_state()["state"]["windows"]
                           if w["name"] == "##MobileVariantPicker")
            assert (surface["x"], surface["y"], surface["w"], surface["h"]) == (0, 0, 320, 640)
            if action == "Back":
                emu.send("physical_key down AC Back")
                emu.send("physical_key up AC Back")
                emu.wait_frames(5)
                assert not emu.find_item("##MobileVariantPicker", "Continue")
                assert emu.query_state()["state"]["mobile"]["currentScreen"] == 7
            else:
                assert_focused("Continue")
                if action == "Start fresh":
                    press("button", 14)
                else:
                    press("axis", 0, 32767)
                assert_focused("Start fresh")
                if action == "Continue":
                    press("axis", 0, -32768)
                    assert_focused("Continue")
                press("button", 0)
                emu.wait_frames(5)
                assert emu.query_state()["state"]["mobile"]["currentScreen"] == 0
                if action == "Start fresh":
                    emu.wait_frames(5)
                    assert progress(emu) != saved
                    assert emu.send("suspend_state path")["path"] == str(checkpoint)
                else:
                    assert progress(emu) == saved
            assert checkpoint.exists()
    finally:
        emu.stop()


def test_continue_preview_tracks_checkpoint_frame_and_aspect(suspend_environment, tmp_path):
    images = pytest.importorskip("PIL.Image")
    image_ops = pytest.importorskip("PIL.ImageChops")
    executable, game = suspend_environment
    emu = launch(executable)
    try:
        boot_game(emu, game)
        emu.pause()
        observed_slots = []
        # Cover the old interlace + accelerated scanlines value in both
        # standards, then a corrected NTSC preview in the reused slot.
        cases = (((205, 24, 178), 0.857141, True),
                 ((22, 169, 79), 1.03964, True),
                 ((247, 126, 28), 0.857141, False))
        for color, base_par, legacy in cases:
            emu.send("suspend_state save")
            checkpoint = Path(emu.send("suspend_state path")["path"])
            observed_slots.append(checkpoint)
            # Give otherwise identical saves distinct frames to detect stale
            # previews when the two-slot checkpoint storage wraps around.
            with zipfile.ZipFile(checkpoint) as archive:
                assert archive.read("thumbnail.png")
                entries = {name: archive.read(name) for name in archive.namelist()
                           if name != "thumbnail.png"}
            frame = BytesIO()
            images.new("RGB", (336, 448), color).save(frame, format="PNG")
            entries["thumbnail.png"] = frame.getvalue()
            info = json.loads(entries["savestateinfo.json"])
            info["objects"][0].update(thumbnail_x1=44, thumbnail_x2=212,
                                      thumbnail_y1=16, thumbnail_y2=240,
                                      thumbnail_pixel_aspect=base_par * (1 if legacy else 2))
            entries["savestateinfo.json"] = json.dumps(info).encode()
            with zipfile.ZipFile(checkpoint, "w", zipfile.ZIP_DEFLATED) as archive:
                for name, data in entries.items():
                    archive.writestr(name, data)

            emu.send("set_window_size 1280 720")
            emu.send("mobile_screen browser")
            emu.wait_frames(5)
            item = next(i for i in emu.list_items() if i.get("label") == "##tile_0")
            emu.click(item["window"], item["label"])
            emu.wait_frames(3)
            screenshot = tmp_path / "checkpoint-picker.png"
            for width, height in ((320, 640), (640, 320)):
                emu.send(f"set_window_size {width} {height}")
                for _ in range(20):
                    emu.wait_frames(2)
                    emu.send(f"ui_screenshot {screenshot}")
                    with images.open(screenshot) as rendered:
                        difference = image_ops.difference(
                            rendered.convert("RGB"), images.new("RGB", rendered.size, color))
                        box = difference.convert("L").point(lambda p: 0 if p else 255).getbbox()
                    if box and (box[2] - box[0]) * (box[3] - box[1]) > 1000:
                        break
                else:
                    pytest.fail(f"The picker did not show the active checkpoint's {color} preview")
                aspect = (box[2] - box[0]) / (box[3] - box[1])
                assert aspect == pytest.approx(336 * base_par / 224, abs=0.04)
                assert (box[2] + box[0]) / 2 == pytest.approx(width / 2, abs=2)
            emu.send("physical_key down AC Back")
            emu.send("physical_key up AC Back")
            emu.wait_frames(5)
        assert observed_slots[0] == observed_slots[2] != observed_slots[1]
    finally:
        emu.stop()


def test_checkpoint_preview_omits_simulated_scanline_gaps(suspend_environment, tmp_path):
    executable, game = suspend_environment
    settings = tmp_path / "config" / "altirra" / "settings.ini"
    with settings.open("a") as ini:
        ini.write('"PerformancePreset" = 3\n"FxScanlines" = 1\n')

    with AltirraTestHarness(executable=executable, extra_args=["--ui-mode", "gaming"]) as emu:
        emu.close_dialog("SetupWizard")
        boot_game(emu, game)
        emu.wait_frames(5)
        emu.pause()
        emu.send("suspend_state save")
        checkpoint = Path(emu.send("suspend_state path")["path"])
        rendered = tmp_path / "display.png"
        emu.screenshot(str(rendered))
        with zipfile.ZipFile(checkpoint) as archive:
            width, height = struct.unpack_from(">II", archive.read("thumbnail.png"), 16)
            info = json.loads(archive.read("savestateinfo.json"))["objects"][0]
        _, display_height = struct.unpack_from(">II", rendered.read_bytes(), 16)
        assert display_height == 2 * height
        assert width == 2 * (info["thumbnail_x2"] - info["thumbnail_x1"])
        assert height == info["thumbnail_y2"] - info["thumbnail_y1"]
        assert info["thumbnail_pixel_aspect"] == pytest.approx(0.857141)


def test_back_in_disk_side_picker_keeps_disk_drives_open(suspend_environment):
    executable, image = suspend_environment
    games = image.parent / "games"
    games.mkdir()
    sides = [games / f"Test Game - Disk {side}.xfd" for side in (1, 2)]
    for disk in sides:
        disk.write_bytes(bytes(720 * 128))
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    ini.write_text(ini.read_text() + '[User\\AltirraSDL\\GameLibrary]\n'
                   f'"SourceCount" = 1\n"Source0.Path" = "{games.as_posix()}"\n')

    emu = launch(executable)
    try:
        emu.send("mobile_screen browser")
        emu.send(f"boot_image {sides[0]}")
        emu.wait_frames(10)
        emu.send("mobile_hamburger")
        emu.wait_frames(3)
        emu.click("##MobileMenu", "Disk Drives")
        emu.wait_frames(3)
        emu.click("##MobileDiskMgr", "Side")
        emu.wait_frames(3)
        assert emu.find_item("##MobileVariantPicker", "Cancel")

        emu.send("physical_key down AC Back")
        emu.send("physical_key up AC Back")
        emu.wait_frames(4)
        assert not emu.find_item("##MobileVariantPicker", "Cancel")
        assert emu.find_item("##MobileDiskMgr", "Side")
        assert emu.query_state()["state"]["disks"][0]["path"] == str(sides[0])
    finally:
        emu.stop()


def test_resume_on_startup_restores_checkpoint_without_manual_action(suspend_environment):
    executable, image = suspend_environment
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    ini.write_text(ini.read_text() + '"AutoRestoreOnStart" = 1\n'
                   '[User\\AltirraSDL\\UI]\n"Mode" = 1\n')

    first = launch(executable)
    try:
        boot_game(first, image)
        assert first.send("suspend_state save")["ok"]
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    second = launch(executable)
    try:
        assert second.query_state()["state"]["mobile"]["gameLoaded"]
        assert second.send("mem_read 4000")["bytes"] == [0x5A]
    finally:
        second.stop()


@pytest.mark.parametrize("playing", [True, False])
def test_android_recovery_ignores_library_startup(suspend_environment, monkeypatch, playing):
    executable, image = suspend_environment
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    # No saved choice, as after a first run: the library is the default.
    ini.write_text(ini.read_text().replace('"AutoRestoreOnStart" = 1\n', "")
                   + '[User\\AltirraSDL\\UI]\n"Mode" = 1\n')

    def background_and_kill(emu):
        assert emu.send("app_lifecycle background")["ok"]
        time.sleep(0.5)
        emu._proc.kill()
        emu._proc.wait(timeout=5)

    first = launch(executable)
    try:
        boot_game(first, image)
        assert first.send("suspend_state save")["ok"]
        background_and_kill(first)
    finally:
        first.stop()

    # A start by the user follows the setting.
    second = launch(executable)
    try:
        assert not second.query_state()["state"]["mobile"]["gameLoaded"]
        if not playing:
            background_and_kill(second)
    finally:
        second.stop()

    # Recovery reopens a game only if one was open in the background.
    monkeypatch.setenv("ALTIRRA_TEST_ACTIVITY_RESTORED", "1")
    third = launch(executable)
    try:
        assert third.query_state()["state"]["mobile"]["gameLoaded"] is playing
        if playing:
            assert third.send("mem_read 4000")["bytes"] == [0x5A]
    finally:
        third.stop()


def test_crash_during_startup_restore_opens_library_once(suspend_environment):
    executable, image = suspend_environment
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    ini.write_text(ini.read_text() + '"AutoRestoreOnStart" = 1\n'
                   '[User\\AltirraSDL\\UI]\n"Mode" = 1\n')
    first = launch(executable)
    try:
        boot_game(first, image)
        assert first.send("suspend_state save")["ok"]
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    # Record an interrupted restore. Killing a restore in time would be a race.
    marker = '"Startup game" ='
    text = ini.read_text()
    line = next(line for line in text.splitlines() if line.startswith(marker))
    ini.write_text(text.replace(
        line, line + "\n" + line.replace("Startup game", "Opening game")))

    for loaded in (False, True):
        emu = launch(executable)
        try:
            assert emu.query_state()["state"]["mobile"]["gameLoaded"] is loaded
        finally:
            emu.stop()


@pytest.mark.parametrize("policy", [1, 2])
def test_library_launch_preference(suspend_environment, policy):
    executable, image = suspend_environment
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    ini.write_text(ini.read_text() + f'"GameLaunch" = {policy}\n')
    emu = launch(executable)
    try:
        boot_game(emu, image)
        emu.pause()
        saved = progress(emu)
        emu.send("suspend_state save")
        emu.send("mobile_screen browser")
        emu.wait_frames(5)
        tile = next(item for item in emu.list_items() if item["label"] == "##tile_0")
        emu.click(tile["window"], tile["label"])
        emu.wait_frames(5)
        assert emu.query_state()["state"]["mobile"]["currentScreen"] == 0
        assert emu.get_sim_state()["paused"] is (policy == 2)
        assert not emu.find_item("##MobileVariantPicker", "Continue")
        if policy == 2:
            assert progress(emu) == saved
        else:
            wait_for_game(emu, 0x5A)
            assert progress(emu) != saved
    finally:
        emu.stop()


def test_nightly_prompt_precedes_library_and_checkpoint_restore(suspend_environment,
                                                                monkeypatch):
    executable, image = suspend_environment
    ini = Path(os.environ["XDG_CONFIG_HOME"]) / "altirra" / "settings.ini"
    ini.write_text(ini.read_text() + '"AutoRestoreOnStart" = 1\n'
                   '[User\\AltirraSDL\\UI]\n"Mode" = 1\n')
    first = launch(executable)
    try:
        boot_game(first, image)
        first.send("suspend_state save")
        first._proc.kill()
        first._proc.wait(timeout=5)
    finally:
        first.stop()

    monkeypatch.setenv("ALTIRRA_NIGHTLY_TEST_MANIFEST",
                       f"AltirraSDL-Nightly-1\n{'a' * 40} 2200000000 4.50.32 8192 {'3' * 64}\n")
    second = launch(executable)
    process = second._proc
    try:
        second.wait_frames(5)
        assert second.find_item("##NightlyUpdateScreen", "Later")
        state = second.query_state()["state"]
        assert not state["mobile"]["gameLoaded"]
        tick = state["sim"]["emulationTick"]
        second.wait_frames(5)
        assert second.get_sim_state()["emulationTick"] == tick
        assert not second.find_item("##GameList", "##tile_0")

        second.click("##NightlyUpdateScreen", "Later")
        wait_for_game(second, 0x5A)
        second.wait_frames(5)
        assert second.query_state()["state"]["mobile"]["gameLoaded"]
        assert not second.find_item("##NightlyUpdateScreen", "Later")
    finally:
        second.stop()
    _, stderr = process.communicate()
    decoded = stderr.index(b"using checkpoint decoded during update check")
    restored = stderr.index(b"restored previous session from checkpoint")
    presented = stderr.index(b"presented the first restored game frame and resumed audio")
    assert decoded < restored < presented
