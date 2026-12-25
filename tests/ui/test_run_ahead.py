"""A predicted display frame must not advance committed emulation."""
from .test_netplay_input import bridge, emu  # noqa: F401


def test_run_ahead_preserves_checkpoint_and_future_input(emu):
    with bridge(emu) as control:
        control.frame(180)
        control.ping()
        emu.send("physical_key down Right")
        emu.wait_frames(3)
        initial = emu.send("netplay_checkpoint save start")
        joystick = emu.mem_read(0xD300, 1)
        assert joystick == [0xF7]

        def advance(depth):
            trajectory = []
            for _ in range(8):
                if depth:
                    before = emu.send("netplay_checkpoint hash")
                    assert emu.send(f"run_ahead_probe {depth}")["status"] == ""
                    assert emu.send("netplay_checkpoint hash") == before
                    assert emu.mem_read(0xD300, 1) == joystick
                control.frame(1)
                control.ping()
                trajectory.append(emu.send("netplay_checkpoint hash"))
            return trajectory

        baseline = advance(0)
        for depth in (1, 2, 3):
            assert emu.send("netplay_checkpoint restore start") == initial
            assert advance(depth) == baseline
        for invalid in ("0", "4", "-1", "3extra", "1 2"):
            assert not emu.send_raw(f"run_ahead_probe {invalid}")["ok"]
        emu.send("physical_key up Right")
        emu.wait_frames(3)
        assert emu.mem_read(0xD300, 1) == [0xFF]

        emu.send("netplay_profile disk_create")
        assert emu.send("run_ahead_probe")["status"] == "Disk attached"


def test_run_ahead_shows_next_frame_without_advancing_guest(emu, tmp_path):
    import struct

    # Disable NMI and DMA, then write a changing color and audio frequency
    # after each WSYNC. Register addresses follow ANTIC, GTIA and POKEY
    # WriteByte. Each next frame is visibly distinct even without input.
    program = bytes.fromhex("78 A900 8D0ED4 8D00D4 A200 E8 8E0AD4 8E1AD0 8E00D2 4C0B20")
    image = tmp_path / "raster.xex"
    image.write_bytes(b"\xff\xff" + struct.pack("<HH", 0x2000, 0x2000 + len(program) - 1)
                      + program + struct.pack("<HHH", 0x2E0, 0x2E1, 0x2000))

    def pixels():
        path = tmp_path / "display.png"
        emu.send(f"screenshot {path}")
        return path.read_bytes()

    with bridge(emu) as control:
        emu.send(f"boot_image {image}")
        control.pause()
        control.frame(180)
        control.ping()
        initial = emu.send("netplay_checkpoint save raster")
        expected = [pixels()]
        for _ in range(4):
            control.frame(1)
            control.ping()
            expected.append(pixels())
            if len(expected) == 2:
                first_hash = emu.send("netplay_checkpoint hash")
        # No two reference frames match, so stale pixels cannot pass.
        assert len(set(expected)) == len(expected)
        for depth in (1, 2, 3):
            assert emu.send("netplay_checkpoint restore raster") == initial
            assert emu.send(f"run_ahead_probe {depth}")["status"] == ""
            assert emu.send("netplay_checkpoint hash") == initial
            assert pixels() == expected[depth]
            control.frame(1)
            control.ping()
            assert emu.send("netplay_checkpoint hash") == first_hash
            assert pixels() == expected[1]


def test_run_ahead_suspends_for_fujinet_and_recovers_after_detach(emu):
    from .test_fujinet import free_port

    with bridge(emu) as control:
        control.frame(180)
        control.ping()
        assert emu.send("run_ahead_probe")["status"] == ""
        assert emu.send(f"fujinet listen {free_port()} 0 100")["listening"]
        before = emu.send("netplay_checkpoint hash")
        assert emu.send("run_ahead_probe")["status"] == "Peripheral attached"
        assert emu.send("netplay_checkpoint hash") == before
        assert emu.send("fujinet status")["listening"]
        emu.send("fujinet disconnect")
        assert emu.send("run_ahead_probe")["status"] == "Peripheral attached"
        control.device_remove("netsio")
        control.frame(180)
        control.ping()
        assert emu.send("run_ahead_probe")["status"] == ""
