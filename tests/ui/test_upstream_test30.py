"""Exercise the debugger commands added in Altirra 4.50 test30."""
from .harness import AltirraTestHarness


def test_debugger_custom_command_and_raster_actions(request, tmp_path, monkeypatch):
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))
    config = tmp_path / "altirra"
    config.mkdir()
    (config / "settings.ini").write_text(
        '[User\\AltirraSDL]\n"ShownSetupWizard" = 1\n', encoding="utf-8"
    )
    with AltirraTestHarness(
        executable=request.config.getoption("--emu-path"),
        extra_args=["--ui-mode", "desktop"],
    ) as emu:
        emu.send("run_command Debug.Break")
        emu.wait_frames(4)
        emu.send('debugger_console as .customcmd1 "e 0600 A5"')
        emu.send("run_command Debug.CustomCommand1")
        emu.wait_frames(4)
        assert emu.mem_read(0x0600) == [0xA5]

        for command in ("Debug.RunToEndOfFrame", "Debug.RunToVBlank"):
            assert emu.send(f"query_command {command}")["enabled"]
            emu.send(f"run_command {command}")
            for _ in range(24):
                emu.wait_frames(1)
                if not emu.get_sim_state()["running"]:
                    break
            else:
                raise AssertionError(f"{command} did not return to the debugger")
