# Android background recovery investigation

A Pixel 7 report described a black screen after leaving a running game in the
background for a while. No device was attached during this investigation, so the
exact device failure has not been reproduced.

The default Android display backend is SDL_GPU/Vulkan. Android builds previously
accepted any existing `android/SDL3` directory. CI's broad cache fallback could
therefore restore an older SDL despite `setup_sdl3.sh` specifying 3.4.14. The local
checkout was actually 3.4.4. In that version Vulkan surface loss could repeatedly
recreate the swapchain against the lost surface. SDL 3.4.14 also recreates the
surface. Setup now verifies the pinned commit on every scripted build, aligns
Java sources, and invalidates native caches when revisions change. Dirty source
checkouts are preserved and reported rather than overwritten.

SDL's default Android pause behavior can block inside event pumping before the
application receives its background events. The app now disables that blocking
and uses its own suspended loop, allowing main-thread input release and saves
before process termination. Suspend files are replaced atomically; their media
identity and actual pause state are persisted. Startup recovery clears the game
browser overlay and does not override an explicit command-line boot image.

## Startup choice and process recovery

**When Altirra starts, open** selects the Game Library or the last game for a
start by the user. It does not control recovery. When Android closes the
process in the background and the user returns, it restores the activity with a
saved state `Bundle`. `AltirraActivity` reports that before the SDL thread starts.
If a game was open when the app entered the background, startup continues it from
its latest checkpoint with either setting. A restored activity ignores its
original file or shortcut intent, which would restart that game.

Removing the app from recents, Exit Emulator, Force stop and a reboot leave no
saved state, so the next start follows the setting. A new file or shortcut intent
always takes priority. After a Nightly update, the build commit shows that the
new version is running and the game that was open is continued.

Startup records the game before restoring it and removes the record after three
seconds, on entering the background or on a clean exit. If the record is still
there on the next start, the library opens with an explanation, so a checkpoint
that crashes cannot be opened in a loop. Browser builds do not use this record
because their storage is flushed later.

## Remaining OpenGL fallback work

If Android replaces a lost EGL context, SDL emits `SDL_EVENT_RENDER_DEVICE_RESET`.
The optional OpenGL fallback currently has no complete handling for this event.
The display backend, ImGui renderer and independent UI texture caches retain old
object names. Calling ordinary destructors in the replacement context is unsafe:
stale names can refer to unrelated new objects, and the backend owns the obsolete
SDL context.

A complete fix needs explicit resource abandonment/recreation for the display,
ImGui font atlas, virtual keyboard, icons, emotes, library artwork, help/rewind
previews and debugger textures. CPU frame data and simulator/UI state must remain
intact. Changing activity recreation hints does not preserve a lost EGL context.
No partial GL reset handler is installed.

Physical validation should cover repeated app switching and screen lock during
running and manually paused games, both a live activity and Android process
termination, and forced EGL context replacement with the asset views open.
Check game pixels, controls, audio, fonts, artwork and preserved progress.
Desktop headless regressions cover suspend/foreground run state, process-loss
checkpoint recovery, temporary menu pauses and failed checkpoint replacement;
they do not simulate a mobile GPU context loss.
