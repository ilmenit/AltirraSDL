"""Optional Linux comparison of timing modes with isolated SDL profiles."""
import argparse
import os
from pathlib import Path
import sys
import tempfile
import time

from .harness import AltirraTestHarness


def sample(emu):
    state = emu.query_state()["state"]
    # Linux proc(5) fields 14 and 15, after the parenthesized process name.
    fields = Path(f"/proc/{emu._proc.pid}/stat").read_text().rsplit(")", 1)[1].split()
    cpu = (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
    return time.monotonic(), cpu, state["sim"]["emulationTick"], state["timing"]


def measure(args, name, depth, skip):
    with tempfile.TemporaryDirectory() as directory:
        os.environ["XDG_CONFIG_HOME"] = directory
        profile = Path(directory) / "altirra/settings.ini"
        profile.parent.mkdir()
        profile.write_text('[User\\AltirraSDL\\Profiles\\00000000]\n'
                           f'"View: Run ahead" = {depth}\n'
                           f'"View: Presentation skip" = {skip}\n')
        with AltirraTestHarness(executable=args.emu_path,
                                extra_args=["--pacing=realtime", "--ntsc"]) as emu:
            emu.send("set_window_size 1280 720")
            if args.xex:
                emu.boot_image(str(args.xex.resolve()))
            emu.resume()
            emu.send("set_speed normal")
            time.sleep(3)
            start, cpu0, tick0, initial = sample(emu)
            time.sleep(args.seconds)
            end, cpu, tick, timing = sample(emu)
            if tick <= tick0 or (timing["runAheadFrames"], timing["skipMode"]) != (depth, skip):
                raise RuntimeError(f"{name} did not run with the requested settings")
            elapsed = end - start
            skipped = timing["skipped"] - initial["skipped"]
            status = timing["runAheadStatus"] if depth else ""
            print(f"{name:12} {100 * (cpu - cpu0) / elapsed:6.1f} "
                  f"{(tick - tick0) / elapsed:10.0f} {skipped:7} "
                  f"{timing['effectiveRunAhead']:5} "
                  f"{timing['previewNs'] / 1e6:10.2f} {status}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emu-path")
    parser.add_argument("--xex", type=Path, help="Local Atari executable to run in each mode")
    parser.add_argument("--seconds", type=int, default=5, help="Measurement time per mode")
    args = parser.parse_args()
    if not sys.platform.startswith("linux") or args.seconds <= 0:
        parser.error("Requires Linux /proc and a positive measurement time")
    if args.xex and (not args.xex.is_file() or args.xex.suffix.lower() != ".xex"):
        parser.error("Provide a readable .xex file")
    os.environ.update(SDL_VIDEO_DRIVER="dummy", SDL_AUDIO_DRIVER="dummy",
                      ALTIRRA_DISPLAY_BACKEND="sdlrenderer")
    print("Mode           CPU%    ticks/s skipped depth preview-ms status")
    for depth in range(4):
        measure(args, f"Ahead {depth}" if depth else "Standard", depth, 0)
    for skip, label in enumerate(("Automatic", "Half", "Third"), 1):
        measure(args, label, 0, skip)


if __name__ == "__main__":
    main()
