# Latency and frame skipping

Open **Configure System → Speed** on desktop or **Settings → Performance**
in Gaming Mode. Changes apply during play and follow the current profile.
The default is full-rate presentation with run-ahead and frame delay off.

## Quick setup

Both setup wizards and the settings pages offer the same timing presets.
On narrow screens their labels shorten to Normal, Fast and Eco.

- **Standard** leaves timing optimizations off.
- **Responsive** requests one frame of run-ahead. Native builds also allow
  up to 4 ms of frame delay when VSync is active.
- **Efficient** automatically skips presentation when the machine falls
  behind. The separate Gaming Mode visual preset controls effects and filters.

Each preset requests one GPU frame in flight and preserves your VSync
choice. Manual adjustments can produce a Custom configuration. You can
switch back by choosing a preset. On first setup, Responsive avoids
suggesting expansions that block prediction. You can still enable them.

## Choosing settings

| Goal | Start here | Trade-off |
| --- | --- | --- |
| Reduce game input lag | Set **Run-ahead limit** to **1 frame** for a local game with a delayed response. | Extra emulation and a checkpoint every frame. A game with immediate response can show a correction when input changes. |
| Sample controls closer to refresh | Enable **Vertical Sync** and try a **Max frame delay** of 4 ms. | The actual delay depends on time spent waiting for refresh. Leave it at zero if the display stutters. |
| Minimize GPU queueing | Leave **GPU frames in flight** at 1 on SDL_GPU. | Try 2 or 3 if a GPU needs more queued work to run smoothly. Queuing may delay visible input. |
| Help a slower phone or computer | Choose **Efficient** timing. In Gaming Mode try **Efficient** visuals too. | Skipping saves conversion, upload, effects and UI rendering. It cannot fix a CPU that struggles with the emulated hardware alone. |
| Reduce graphics work consistently | Show every second or third frame. | At 60 Hz this displays about 30 or 20 updates per second. Simulation and audio keep their own full cadence. |

Choosing run-ahead turns off frame skipping and vice versa. Frame delay
is inactive while skipping.
Automatic skipping tolerates brief jitter, skips at most two frames in a
row and returns to full presentation when the machine catches up. The
existing FPS counter measures emulation cadence, including skipped frames.

Sound follows the committed frame. If controls feel responsive but sound
arrives late, lower **Latency** in Audio Options or Gaming Mode's
**Settings → Audio** in 10 ms steps. Increase the buffer again if audio
crackles. The video timing options leave this preference alone.

Use **View → Renderer** or **Settings → Display** for the separate
[renderer preference](shader-startup-recovery.md). Auto checks compatibility
and shader output at startup. Changing the renderer takes effect on the
next launch because the window, UI and cached textures depend on it.

## What happens during play

**Run-ahead** commits one normal frame, captures an in-memory checkpoint,
then predicts one to three frames with the current input held. Only the
last predicted picture is shown. A separate POKEY renderer keeps
speculative sound out of the audio stream. The simulator restores the committed state before
processing the next input. The settings page shows the last check.

This is the single-instance technique described in the
[Libretro run-ahead guide](https://docs.libretro.com/guides/runahead/).
[RetroArch preemptive frames](https://www.libretro.com/index.php/retroarch-1-15-0-release/)
instead replay previous frames when controller input changes. That approach
would require tracking changes to keyboard, console, joystick and timed
input across each saved frame. AltirraSDL uses one checkpoint for the
entire prediction and keeps online rollback separate.

### Choosing and testing a limit

Start with one frame. Libretro's frame-stepping test counts frames from a
button press until the first visible response with run-ahead disabled. Repeat at
different points. Subtract one from the shortest count, as recommended by
Libretro. A response on the first frame means leave prediction off. A
response on the third frame suggests a limit of two. Excess prediction can
make motion jump even on a fast CPU.

Play normally for several seconds, then return to the timing controls.
They show the last effective depth, average frame work versus the time
available, and how much of that work was prediction. For example, 12 ms of
work against a 16.7 ms frame leaves about 4.7 ms for other costs. This
measurement excludes final presentation waits and pacing. It does not
measure physical input-to-screen latency. The browser uses a shorter
budget to leave time for its animation callback.

Four consecutive frames above 90% of the budget reduce prediction by one
frame. Intermittent overload also counts, with each lighter frame removing
one strike. Prediction can pause completely. After about 180 frames below
two thirds of the budget, the emulator tries one more frame, up to the
saved limit. Occasional slower frames extend the wait. This testing runs
on the actual game and renderer. Changing the limit, cold resetting the
machine or changing frame rate starts a new measurement.

### Compatibility

Prediction is restricted to compatible 6502 Atari computer configurations
with mono POKEY, digital controls and no external peripherals. Try an
executable after loading finishes or a plain 2, 4, 8 or 16 KB ROM.
Disk and cassette images, FujiNet/NetSIO (even disconnected), writable or
banked cartridges, 5200 mode, rewind, temporal video effects, monitoring
and debugger features can prevent prediction. An unsupported configuration
keeps running normally. If restoring a captured checkpoint fails, the
simulator pauses.

### Presentation

**Frame delay** uses the time between a blocking presentation and the next
input poll. Like [RetroArch's adaptive delay](https://github.com/libretro/RetroArch/blob/master/gfx/video_driver.c),
it adjusts to available time. AltirraSDL measures blocking time directly,
raises the delay by at most 0.25 ms per frame, and cuts it on a missed
refresh. Time already spent in the software pacer counts toward the delay.
VSync still requires a display rate close to the emulated rate. PAL at
50 Hz on a 60 Hz display normally uses software pacing alone.

**GPU frames in flight** controls the
[SDL GPU queue limit](https://wiki.libsdl.org/SDL3/SDL_SetGPUAllowedFramesInFlight).
The driver and compositor control the physical swapchain image count.
OpenGL and compatibility renderers do not expose this control. Browser
builds use animation callbacks and omit native VSync, delay and queue
controls.

During online play, local prediction, frame delay and presentation skipping
are suspended and queue changes are deferred. The same three optimizations
stay out of recording, debugger, bridge automation, nonstandard speed and
menu paths. Warp retains its original separate frame-dropping behavior.

## Repeatable Linux performance check

With a Linux release build and the UI test harness available, run
`python3 -m tests.ui.benchmark_frame_timing` from the repository root.
Optionally pass `--xex /path/to/game.xex` to repeat the comparison on
a local executable. Use a game with an unattended title screen or demo.
The test uses temporary settings, NTSC, dummy audio and a 1280 × 720
software display. It warms up each mode for three seconds and samples
for five seconds by default. Use `--seconds 20` for a longer sample.

Compare CPU time as a percentage of one core and emulation ticks per
second. A lower tick rate means emulation slowed down. The skipped column
counts omitted presentations during the sample. Depth and prediction
time are the final effective depth and recent average prediction cost.
These numbers depend on system load. Check the in-game measurements
separately for a particular GPU or phone.
