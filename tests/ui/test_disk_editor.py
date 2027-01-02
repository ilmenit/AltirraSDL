"""Exercise the SDL disk editor through its registered Tools command."""

from .test_explorers import click, enter, make_disk, save_file


def test_new_image_sector_edit_and_save(emu, tmp_path):
    emu.send("file_dialog_builtin on")
    emu.send("set_window_size 1280 900")
    emu.send("run_command Tools.DiskEditor")
    emu.wait_frames(6)
    click(emu, "Disk Editor", "File")
    click(emu, "", "New...")
    click(emu, "New Disk Image", "OK")

    click(emu, "Disk Editor", "Disk view")
    click(emu, "", "Table view")
    first = next(item for item in emu.list_items("Disk Editor") if item["label"] == "1")
    emu.send(f"click_at {first['x'] + 10} {first['y'] + first['h'] / 2}")
    emu.wait_frames(6)
    click(emu, "Disk Editor", "Edit sector data")
    enter(emu, "Sector Editor", "##Byte0", "A5", True)
    click(emu, "Sector Editor", "OK")

    click(emu, "Disk Editor", "Edit")
    click(emu, "", "Undo")
    click(emu, "Disk Editor", "Edit")
    click(emu, "", "Redo")
    click(emu, "Disk Editor", "File")
    click(emu, "", "Save As...")
    target = tmp_path / "edited.atr"
    save_file(emu, target)
    assert target.read_bytes()[16] == 0xA5

    click(emu, "Disk Editor", "File")
    click(emu, "", "Close")
    assert not any(item["label"] == "Edit sector data" for item in emu.list_items("Disk Editor"))


def test_save_as_rejects_replaced_mounted_image(emu, tmp_path):
    original = tmp_path / "original.atr"
    replacement = tmp_path / "replacement.atr"
    make_disk(original)
    make_disk(replacement)

    emu.send(f"attach_disk 0 {original}")
    emu.wait_frames(8)
    emu.send("run_command Tools.DiskEditor")
    emu.wait_frames(6)
    click(emu, "Disk Editor", "File")
    click(emu, "", "Open Mounted Image...")
    click(emu, "Select Mounted Disk Image", "D1:")
    click(emu, "Disk Editor", "File")
    click(emu, "", "Save As...")

    emu.send(f"attach_disk 0 {replacement}")
    emu.wait_frames(8)
    target = tmp_path / "unexpected.atr"
    save_file(emu, target)

    assert not target.exists(), "Save As wrote the replacement disk"
    click(emu, "Disk Editor Error", "OK")
    click(emu, "Disk Editor", "File")
    click(emu, "", "Close")
