#!/usr/bin/env python3
"""Run the supplied GTIA2RGB demonstrations through the SDL frontend."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import sys
import time

from PIL import Image, ImageChops

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/ui"))
sys.path.insert(0, str(ROOT / "src/AltirraSDL/AltirraBridge/sdk/python"))
from altirra_bridge import AltirraBridge
from harness import AltirraTestHarness

DEMOS = (
    "demo_matrix", "demo_nc", "demo_plasma", "demo_testrgb",
    "demo_viewer", "demo_viewer1", "demo_viewer2",
)


def frame(bridge, count):
    bridge.frame(count)
    bridge.ping()


def video_state(emu):
    return emu.query_state()["state"]["videoOutput"]


def connect(emu, directory):
    token = directory / f"altirra-bridge-{emu._proc.pid}.token"
    deadline = time.monotonic() + 10
    while not token.is_file():
        if time.monotonic() >= deadline:
            raise TimeoutError("AltirraBridge token file did not appear")
        time.sleep(0.05)
    return AltirraBridge.from_token_file(str(token))


def screenshot(emu, path):
    emu.screenshot(str(path))
    with Image.open(path) as image:
        rgb = image.convert("RGB")
    if rgb.size == (752, 480):
        return rgb.resize((752, 240), Image.Resampling.NEAREST)
    return rgb


def compare_rgb444(actual, expected, out):
    assert actual.size == (752, 240), actual.size
    assert expected.size == (640, 224), expected.size
    # ANTIC NORMAL starts at CPU cycle 24. The crop starts at pixel 144
    # of the 912-pixel raster. The overlay displays the previous group.
    region = actual.crop((48, 8, 688, 232))
    diff = ImageChops.difference(region, expected)
    region.save(out / "demo_testrgb-col80.png")
    diff.save(out / "demo_testrgb-difference.png")
    assert diff.getbbox() is None, f"RGB444 differs at {diff.getbbox()}"
    return region.width * region.height


def synthetic_screen(bridge, width):
    bridge.hwpoke(0xD400, 0)
    bridge.hwpoke(0xD01B, 0)
    bridge.hwpoke(0xD01D, 0x68)
    bridge.hwpoke(0xD010, 0)
    for _ in range(8):
        bridge.hwpoke(0xD01E, 0xFF)
    # Two groups, each with a separate LMS per plane/half. The nonzero
    # tail in WIDE must not become a visible character or attribute.
    n = (32, 40, 44)[width - 1]
    dlist = 0x2800
    planes = bytearray()
    display = bytearray()
    for plane in range(8):
        address = 0x4000 + len(planes)
        planes.extend(bytes([0x0F if plane in (2, 3) else 0]) * n)
        planes.extend(bytes([0xFF]) * (64 - n))
        display.extend(struct.pack("<BH", 0x4F, address))
    bridge.memload(0x4000, planes)
    bridge.memload(dlist, display * 2 + struct.pack("<BH", 0x41, dlist))
    bridge.hwpoke(0xD402, dlist & 255)
    bridge.hwpoke(0xD403, dlist >> 8)
    bridge.hwpoke(0xD400, 0x20 | width)
    frame(bridge, 4)


def check_widths(emu, bridge, root):
    bridge.boot_bare()
    for width, count, left in ((1, 64, 112), (2, 80, 48), (3, 88, 32)):
        synthetic_screen(bridge, width)
        image = screenshot(emu, root / f"col80-{count}.png")
        for y in range(8, 24):
            red = [x for x in range(image.width) if image.getpixel((x, y)) == (255, 0, 0)]
            assert red == list(range(left, left + count * 8)), (count, y, red[:8], len(red))
    return image


def check_snapshot(emu, bridge, root, expected):
    state = root / "col80-wide.altstate2"
    bridge.state_save(path=str(state))
    # While the overlay is off the same writes must leave the font intact.
    bridge.hwpoke(0xD01D, 0)
    bridge.hwpoke(0xD010, 0)
    bridge.hwpoke(0xD01E, 0)
    bridge.hwpoke(0xD01D, 0x68)
    frame(bridge, 4)
    assert ImageChops.difference(
        expected, screenshot(emu, root / "font-write-disabled.png")).getbbox() is None

    bridge.hwpoke(0xD010, 0)
    bridge.hwpoke(0xD01E, 0)
    frame(bridge, 4)
    assert ImageChops.difference(
        expected, screenshot(emu, root / "font-write-enabled.png")).getbbox() is not None
    bridge.state_load(path=str(state))
    frame(bridge, 4)
    assert ImageChops.difference(
        expected, screenshot(emu, root / "col80-restored.png")).getbbox() is None


def check_osd(emu, bridge, root):
    switches = ("start", "select", "option")
    for switch in switches:
        emu.input_console(switch)
    frame(bridge, 103)
    for switch in switches:
        emu.input_console(switch, up=True)
    frame(bridge, 2)
    menu = screenshot(emu, root / "gtia2rgb-osd.png")
    assert (255, 255, 85) in set(menu.getdata())
    emu.input_console("select")
    frame(bridge, 2)
    emu.input_console("select", up=True)
    frame(bridge, 2)
    emu.input_console("start")
    frame(bridge, 2)
    emu.input_console("start", up=True)
    frame(bridge, 2)
    assert bridge.device_get("gtia2rgb")["settings"]["pal"] is True
    closed = screenshot(emu, root / "gtia2rgb-osd-closed.png")
    assert (255, 255, 85) not in set(closed.getdata())


def check_palette_and_blend(emu, bridge, root):
    # A two-line raster written by the actual CPU. WSYNC puts both
    # COLBK values on consecutive ANTIC lines at the same cycle.
    address = 0x3000
    code = bytes.fromhex("78 a900 8d0ed4 8d00d4 8d1bd0 "
                         "a94a 8d0ad4 8d1ad0 a98a 8d0ad4 8d1ad0 4c0c30")
    program = root / "alternate-colbk.xex"
    program.write_bytes(struct.pack("<HHH", 0xFFFF, address, address + len(code) - 1)
                        + code + struct.pack("<HHH", 0x02E0, 0x02E1, address))
    cases = (
        ("ntsc-off", False, 0, {(226, 102, 107), (137, 110, 255)}),
        ("pal-off", True, 0, {(206, 90, 221), (86, 145, 251)}),
        ("pal-auto", True, 1, {(206, 90, 221), (86, 145, 251)}),
        ("ntsc-full", False, 2, {(182, 106, 202)}),
        ("pal-full", True, 2, {(145, 114, 255), (147, 121, 215)}),
    )
    for name, pal, blend, expected in cases:
        bridge.device_set("gtia2rgb", True, pal=pal, blending=blend)
        bridge.boot(str(program))
        frame(bridge, 30)
        image = screenshot(emu, root / (name + ".png"))
        actual = {image.getpixel((image.width // 2, y)) for y in range(32, 96)}
        if name == "pal-full":
            # Which ordered correction appears depends on which hue
            # arrives on the odd raster line. Each pair is symmetric in
            # time at equal luma, while the two orderings are distinct.
            assert len(actual) == 1 and actual <= expected, (name, actual)
        else:
            assert actual == expected, (name, actual)


def stock_display(emu, bridge, path):
    bridge.boot_bare()
    bridge.hwpoke(0xD01A, 0x4A)
    frame(bridge, 4)
    return screenshot(emu, path)


def run(args):
    args.out.mkdir(parents=True, exist_ok=True)
    root = args.out.resolve()
    config = root / "config"
    config.mkdir(exist_ok=True)
    os.environ.update({
        "XDG_CONFIG_HOME": str(config),
        "TMPDIR": str(root),
        "SDL_VIDEO_DRIVER": "dummy",
        "SDL_AUDIO_DRIVER": "dummy",
        "ALTIRRA_DISPLAY_BACKEND": "sdlrenderer",
    })
    checks = {}
    baseline = None
    if args.baseline_emulator:
        baseline_config = root / "baseline-config"
        baseline_config.mkdir(exist_ok=True)
        os.environ["XDG_CONFIG_HOME"] = str(baseline_config)
        with AltirraTestHarness(executable=str(args.baseline_emulator.resolve()),
                               extra_args=["--bridge=tcp:127.0.0.1:0"]) as emu:
            emu.close_dialog("SetupWizard")
            with connect(emu, root) as bridge:
                bridge.pause()
                baseline = stock_display(emu, bridge, root / "stock-reference.png")
                bridge.quit()
        os.environ["XDG_CONFIG_HOME"] = str(config)

    with AltirraTestHarness(executable=str(args.emulator.resolve()),
                           extra_args=["--bridge=tcp:127.0.0.1:0"]) as emu:
        emu.close_dialog("SetupWizard")
        with connect(emu, root) as bridge:
            bridge.pause()
            bridge.config("basic", "off")
            bridge.config("randmem", "off")
            frame(bridge, 180)
            stock = bridge.peek(0xD01C, 3)
            assert stock == b"\x0f" * 3, stock.hex()
            stock_frame = stock_display(emu, bridge, root / "stock-atari.png")
            checks["stock_without_device"] = list(stock_frame.size)
            if baseline:
                assert baseline.size == stock_frame.size
                assert ImageChops.difference(baseline, stock_frame).getbbox() is None
                checks["stock_matches_baseline"] = True

            bridge.device_add("gtia2rgb")
            assert bridge.peek(0xD01C, 3) == bytes([1, 2, 10])
            assert bridge.peek(0xD03C, 3) == bytes([1, 2, 10])
            # GTIA CONSOL is still handled by the regular chip.
            assert bridge.peek(0xD01F) == bytes(emu.mem_read(0xD01F, 1))

            for name in DEMOS:
                program = args.demos / (name + ".xex")
                bridge.boot(str(program.resolve()))
                frame(bridge, 240)
                state = video_state(emu)
                assert state["name"] == "gtia2rgb" and state["active"], (name, state)
                image = screenshot(emu, root / (name + ".png"))
                colors = len(set(image.getdata()))
                assert colors > (1 if name == "demo_matrix" else 4), (name, colors)
                checks[name] = {
                    "program_sha256": sha256(program.read_bytes()).hexdigest(),
                    "size": list(image.size),
                    "colors": colors,
                }
                if name == "demo_testrgb" and args.rgb444_reference:
                    with Image.open(args.rgb444_reference) as reference:
                        matched = compare_rgb444(image, reference.convert("RGB"), root)
                    checks[name]["matched_rtl_pixels"] = matched
                print("PASS", name, colors, flush=True)

            wide = check_widths(emu, bridge, root)
            checks["widths"] = [64, 80, 88]
            print("PASS COL80 widths", flush=True)
            check_snapshot(emu, bridge, root, wide)
            checks["font_writes_and_snapshot"] = True
            print("PASS font register gating and save state", flush=True)
            check_osd(emu, bridge, root)
            checks["osd_palette_commit"] = True
            print("PASS OSD opens, changes palette and closes", flush=True)
            check_palette_and_blend(emu, bridge, root)
            checks["palette_and_blend"] = True
            print("PASS NTSC/PAL palettes, OFF, AUTO and FULL", flush=True)

            bridge.device_add("vbxe")
            assert bridge.peek(0xD01C, 3) == bytes([1, 2, 10])
            bridge.poke(0xD01D, 0)
            frame(bridge, 2)
            assert not video_state(emu)["active"]
            bridge.device_remove("gtia2rgb")
            assert bridge.peek(0xD01C, 3) == stock
            checks["vbxe_coexistence_and_detach"] = True
            bridge.quit()
    (root / "results.json").write_text(json.dumps(checks, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emulator", type=Path, required=True)
    parser.add_argument("--demos", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rgb444-reference", type=Path)
    parser.add_argument("--baseline-emulator", type=Path)
    run(parser.parse_args())
