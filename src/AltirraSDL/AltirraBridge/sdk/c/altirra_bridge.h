/*
 * AltirraBridge C SDK — minimal client for the AltirraBridge protocol.
 *
 * This is a single-file dependency: altirra_bridge.h + altirra_bridge.c.
 * Drop both into any C or C++ project. libc + Winsock are the only
 * dependencies. No external libraries.
 *
 * The protocol is line-delimited UTF-8: send a verb + space-separated
 * arguments terminated by '\n', read back a single-line JSON response
 * terminated by '\n'. The SDK handles transport, framing, and the
 * HELLO authentication handshake. Higher-level command wrappers are
 * added per-phase as the protocol grows.
 *
 * See AltirraBridge/docs/PROTOCOL.md for the full wire contract.
 *
 * Threading: not thread-safe. Use one atb_client_t per thread.
 *
 * Error handling: every function that can fail returns an int with 0
 * for success and a negative atb_err_* code on failure. The most
 * recent error message is available via atb_last_error(client).
 */

#ifndef ALTIRRA_BRIDGE_H
#define ALTIRRA_BRIDGE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Error codes (negative). */
#define ATB_OK                  0
#define ATB_ERR_BAD_ARG        -1
#define ATB_ERR_NETWORK        -2
#define ATB_ERR_PROTOCOL       -3
#define ATB_ERR_AUTH           -4
#define ATB_ERR_REMOTE         -5  /* server returned ok=false */
#define ATB_ERR_TOKEN_FILE     -6
#define ATB_ERR_TIMEOUT        -7

/* Opaque client handle. Allocate with atb_create(), free with atb_close(). */
typedef struct atb_client atb_client_t;

/*
 * Create an unconnected client. Returns NULL only on memory exhaustion.
 */
atb_client_t* atb_create(void);

/* Wall-clock budget per command, including both sending and reading.
 * Default 30000 ms, zero disables. On timeout, returns ATB_ERR_TIMEOUT
 * and disconnects. Reconnect and verify state before retrying a write. */
int atb_set_timeout_ms(atb_client_t* c, unsigned int ms);

/*
 * Close the connection (if any) and free the client. Safe to pass NULL.
 */
void atb_close(atb_client_t* c);

/*
 * Connect to a bridge server. addrSpec accepts the same forms as the
 * server's --bridge argument:
 *   "tcp:127.0.0.1:54321"
 *   "unix:/tmp/altirra-bridge.sock"      (POSIX only)
 *
 * NOTE: This does NOT perform the HELLO handshake. Call atb_hello()
 * next, or use atb_connect_token_file() which does both.
 */
int atb_connect(atb_client_t* c, const char* addrSpec);

/*
 * Send the HELLO handshake with the given session token. The server
 * rejects all other commands until HELLO succeeds.
 */
int atb_hello(atb_client_t* c, const char* token);

/*
 * Convenience: read a token file written by the server (first line is
 * the bound address, second line is the token), connect to that
 * address, and perform the HELLO handshake. This is the one-call
 * "connect to a running AltirraSDL --bridge" entry point.
 *
 * The token file path is logged to stderr by the server on startup,
 * something like "/tmp/altirra-bridge-12345.token".
 */
int atb_connect_token_file(atb_client_t* c, const char* tokenFilePath);

/*
 * Send a raw command (must NOT include a trailing newline; the SDK
 * adds it). Reads back a single-line JSON response. The response
 * pointer is owned by the client and remains valid until the next
 * call on the same client. Returns ATB_OK on transport success even
 * if the server returned {"ok":false,...}; check the response text or
 * use the higher-level wrappers below for cooked semantics.
 */
int atb_send(atb_client_t* c, const char* command, const char** outResponse);

/*
 * Higher-level Phase 1 wrappers. Each returns ATB_OK on a successful
 * {"ok":true,...} response, ATB_ERR_REMOTE on a remote error (with the
 * error message available via atb_last_error()), or a negative
 * transport/protocol error.
 */
int atb_ping(atb_client_t* c);
int atb_pause(atb_client_t* c);
int atb_resume(atb_client_t* c);
int atb_frame(atb_client_t* c, unsigned int n);
/* Completion for the last FRAME or RUN_UNTIL. Inspect atb_last_response()
 * for frames_run, stopped_early, reason, pc and cycles_run. */
int atb_frame_status(atb_client_t* c);
int atb_run_frames_and_wait(atb_client_t* c, unsigned int n);
/* Stop on PC (-1 omits it), breakpoint, pause or frame limit. Pass memory
 * as "$80:2,$2000:8" or NULL, history as a count (0..4096). */
int atb_run_until(atb_client_t* c, unsigned int frames, int pc,
		const char* memory, int changed_only, unsigned int history, int cpu);
/* Like FRAME: the following command waits until stepping ends. CLOCK
 * reports exact elapsed cycles/completion, including early breakpoint stops.
 * SCANLINES retains beam X and advances n * 114 machine cycles.
 * Trace and clock JSON payloads are available via atb_last_response(). */
int atb_cycles(atb_client_t* c, unsigned int n);
int atb_scanlines(atb_client_t* c, unsigned int n);
int atb_clock(atb_client_t* c);
/* WARP: enabled > 0 turns warp speed on, 0 turns it off, < 0 only reads.
 * The {"warp","active"} payload is available via atb_last_response(). */
int atb_warp(atb_client_t* c, int enabled);
int atb_pokey_trace_start(atb_client_t* c, unsigned int capacity);
int atb_pokey_trace_read(atb_client_t* c, unsigned int max_events);
int atb_pokey_trace_stop(atb_client_t* c);
int atb_pokey_trace_status(atb_client_t* c);
int atb_quit(atb_client_t* c);

/*
 * Phase 2 — state read.
 *
 * The C SDK keeps these as thin wrappers over the raw protocol: they
 * send the command, parse a few well-known fields out of the JSON
 * response with simple substring scanning, and expose them as
 * struct/buffer outputs. The raw response remains available via
 * atb_last_response() if the caller needs a field that isn't in the
 * struct.
 *
 * No external JSON parser dependency: the bridge protocol responses
 * are flat enough that strstr/sscanf is sufficient. Higher-level
 * Phase 5+ commands with nested structures (HISTORY, PROFILE_TREE)
 * will ship with a tiny single-file JSON peeker as a sibling.
 */

/* CPU register snapshot. */
typedef struct atb_cpu_state {
    unsigned int pc;       /* 16-bit, possibly 24-bit on 65C816 */
    unsigned int a;
    unsigned int x;
    unsigned int y;
    unsigned int s;
    unsigned int p;        /* status flags packed */
    unsigned long cycles;  /* cycle counter since reset */
    char         flags[9]; /* "NV-BDIZC" with letter set or '-' clear */
    char         mode[8];  /* "6502" / "65C02" / "65C816" */
} atb_cpu_state_t;

int atb_regs(atb_client_t* c, atb_cpu_state_t* out);

/*
 * Read `length` bytes from address `addr` into `out_buf`. Returns
 * ATB_OK on success. Maximum length is 16384 (server-enforced); pass
 * the same length you allocated for `out_buf`. The bytes are written
 * in increasing-address order.
 */
int atb_peek(atb_client_t* c, unsigned int addr, unsigned int length,
             unsigned char* out_buf);

/* Read a 16-bit little-endian word at `addr`. Output via `*out`. */
int atb_peek16(atb_client_t* c, unsigned int addr, unsigned int* out);

/*
 * The remaining state-read commands return the raw JSON response
 * line via atb_last_response() — they don't have struct outputs in
 * the C SDK because the field set is large and varies by chip. Most
 * C clients will either pick fields out of the response with
 * substring scans, or pre-process via the Python SDK and pass
 * structured data to C through some other channel.
 *
 * If a real need arises (likely the bridge::sdl SDK example
 * "render a frame from a state vector"), we can add typed structs
 * for ANTIC/GTIA later. For now, keep the C surface minimal.
 */
int atb_antic(atb_client_t* c);
int atb_gtia(atb_client_t* c);
int atb_pokey(atb_client_t* c);
int atb_pia(atb_client_t* c);
/* VBXE state as JSON; local RAM access bypasses CPU MEMAC.
 * Ranges must fit in 512K RAM, with length 1..16384. */
int atb_vbxe(atb_client_t* c);
int atb_vbxe_read(atb_client_t* c, unsigned int addr,
                  unsigned int length, unsigned char* out_buf);
int atb_vbxe_write(atb_client_t* c, unsigned int addr,
                   const unsigned char* data, size_t length);
int atb_dlist(atb_client_t* c);
int atb_hwstate(atb_client_t* c);

/*
 * Configuration and device management. These return typed success/failure
 * only; inspect atb_last_response() for returned JSON fields.
 */
int atb_config_get(atb_client_t* c, const char* key /* NULL for all */);
int atb_config_set(atb_client_t* c, const char* key, const char* value);
int atb_device_list(atb_client_t* c);
int atb_device_get(atb_client_t* c, const char* tag);
int atb_device_add(atb_client_t* c, const char* tag, const char* parent,
                   const char* options /* e.g. "auto_lf=1" or NULL */);
int atb_device_set(atb_client_t* c, const char* tag, int enabled,
                   const char* options /* e.g. "version=126 base=d600" or NULL */);
int atb_device_remove(atb_client_t* c, const char* tag);
int atb_device_clear(atb_client_t* c);

/*
 * Read the GTIA analysis palette as 256 RGB24 entries. `out_rgb`
 * must point to a buffer of at least 768 bytes (256 * 3). Bytes are
 * R0, G0, B0, R1, G1, B1, ...
 */
int atb_palette(atb_client_t* c, unsigned char out_rgb[768]);

/*
 * Upload a 768-byte Adobe Color Table (.act) and run the same
 * palette-fitting solver that Windows Altirra uses in its Color
 * Image Reference dialog. Two passes, matching=None then
 * matching=sRGB. The server updates the active profile's NTSC (or
 * PAL) analog decoder parameters so GTIA composites subsequent
 * frames through a palette that approximates the supplied .act.
 *
 * `act_bytes` must point to exactly 768 bytes (256 * RGB). On
 * success returns ATB_OK and, if `out_rms_error` is non-NULL,
 * writes the solver's final per-channel standard-error there
 * (same metric the Windows dialog reports).
 *
 * Runs synchronously on the server's main thread — typically
 * 50-200 ms wall-clock depending on the .act and CPU. Persists
 * until atb_palette_reset() or atb_cold_reset() is called.
 */
int atb_palette_load_act(atb_client_t* c,
                         const unsigned char act_bytes[768],
                         float* out_rms_error);

/*
 * Restore GTIA's factory-default NTSC and PAL color parameters,
 * undoing any prior atb_palette_load_act(). Returns ATB_OK on
 * success.
 */
int atb_palette_reset(atb_client_t* c);

/*
 * Phase 3 — state write & input injection.
 *
 * The C SDK keeps these as thin command builders. They send a
 * formatted line to the server and parse the {"ok":true} response.
 * For commands that return useful payload (none in Phase 3 beyond
 * acknowledgement), inspect atb_last_response().
 */

/*
 * Write one byte (atb_poke) or a little-endian word (atb_poke16)
 * at `addr`, in bank 0. Both are real CPU bus writes with the CPU's
 * view of memory applied (PORTB banking, cartridge mapping, OS ROM
 * overlay), and neither is side-effect free: a write into an I/O
 * page ($D000-$D7FF) runs the chip's write handler exactly as a
 * `STA $Dxxx` would. Altirra's memory manager has no side-effect-
 * free write, so there is nothing quieter to fall back to.
 */
int atb_poke(atb_client_t* c, unsigned int addr, unsigned int value);
int atb_poke16(atb_client_t* c, unsigned int addr, unsigned int value);

/*
 * Hardware-register poke: the same kind of CPU bus write as
 * atb_poke(), differing only in the bank it targets -- atb_poke()
 * forces bank 0, atb_hwpoke() uses the bank the CPU is currently
 * executing in, so on a 6502 or 65C02 the two are equivalent.
 * Use either to drive ANTIC's DLIST / DMACTL / NMIEN, GTIA's colour
 * registers, etc. from a bare-metal client that has parked the CPU
 * via atb_boot_bare().
 */
int atb_hwpoke(atb_client_t* c, unsigned int addr, unsigned int value);

/*
 * Write `length` bytes from `data` into RAM at `addr`. The bytes
 * are sent inline as base64; works over `adb forward` on Android
 * with no shared filesystem. Maximum length depends on the server-
 * side recv buffer cap (1 MB).
 */
int atb_memload(atb_client_t* c, unsigned int addr,
                const unsigned char* data, unsigned int length);

/*
 * Read `length` bytes (max 65536) starting at `addr` into `out_buf`.
 */
int atb_memdump(atb_client_t* c, unsigned int addr, unsigned int length,
                unsigned char* out_buf);

/*
 * Joystick input. `port` is 0..3 (port 0 = joystick 1, port 1 =
 * joystick 2, etc.). `direction` is one of "centre", "up", "down",
 * "left", "right", "upleft", "upright", "downleft", "downright"
 * (compass forms also accepted: "n", "ne", "e", "se", "s", "sw",
 * "w", "nw", "c"). `fire` non-zero presses the trigger button.
 *
 * The bridge owns its own input slot; injected joystick state does
 * NOT fight with real-gamepad input from the host. Disconnect
 * cleanup automatically releases everything.
 */
int atb_joy(atb_client_t* c, unsigned int port,
            const char* direction, int fire);

/*
 * Push one keystroke into POKEY's queue. `name` is a key
 * identifier ("A", "SPACE", "RETURN", "ESC", "1", ...). Letters
 * are case-insensitive. `shift`/`ctrl` non-zero set the
 * corresponding KBCODE modifier bits.
 */
int atb_key(atb_client_t* c, const char* name, int shift, int ctrl);

/*
 * Hold a key down in POKEY's key matrix (`down` non-zero) or release
 * it, the way the physical keyboard does -- for programs that poll
 * SKSTAT/KBCODE with the keyboard IRQ off, which never see a queued
 * atb_key(). The key stays down until released. `shift`/`ctrl`
 * hold or release the modifier keys alongside; name "all" with
 * `down` zero releases every key and modifier.
 */
int atb_key_raw(atb_client_t* c, const char* name, int down,
                int shift, int ctrl);

/*
 * Set console switch state (active-low). Each non-zero argument
 * holds the corresponding switch down; zero releases it. Pass all
 * zeros to release everything.
 */
int atb_consol(atb_client_t* c, int start, int select, int option);

/*
 * Boot a media file (XEX, ATR, CAS, CAR). The action is queued
 * via the SDL3 deferred-action system and processed at the start
 * of the next main-loop frame. To wait for the boot to complete
 * before reading state, call atb_frame(c, N) afterwards.
 */
int atb_boot(atb_client_t* c, const char* path);
int atb_mount(atb_client_t* c, unsigned int drive, const char* path);

/*
 * Mount a disk image with an explicit write-mode override instead of
 * the drive's existing write mode (if already attached) or the global
 * default. write_mode is one of "ro", "rw" (Real R/W -- writes flush
 * back to the image file), "vrw", or "vrwsafe". Pass NULL for
 * write_mode to get atb_mount()'s default-resolution behaviour.
 */
int atb_mount_mode(atb_client_t* c, unsigned int drive, const char* path, const char* write_mode);

/*
 * Boot the embedded "bare-metal" stub: a 30-byte XEX shipped inside
 * the server that disables IRQs, NMIs, BASIC, and ANTIC DMA and then
 * parks the CPU in an infinite JMP * loop. After this returns, the
 * client owns the machine and can POKE ANTIC $D402/$D403 directly,
 * install a display list anywhere in RAM, enable DMACTL, and write
 * pixel data without any OS code modifying state from under it.
 *
 * settle_frames: number of frames to advance after the BOOT_BARE
 * command so the OS loader has time to jump to the stub and the
 * stub has time to execute (SEI/CLD/STA/JMP*). Pass 180 for a
 * reliable settle (covers both NTSC and PAL OS boot + stub run).
 * Pass 0 to take the machine immediately without waiting.
 *
 * See sdk/c/examples/04_paint.c for the canonical use case.
 */
int atb_boot_bare(atb_client_t* c, unsigned int settle_frames);

int atb_cold_reset(atb_client_t* c);
int atb_warm_reset(atb_client_t* c);

/*
 * Save states.
 *
 * Three modes, all synchronous (no FRAME 1 dance needed):
 *   - PATH:   write/read a server-side .altstate2 file
 *   - SLOT:   in-memory named slot (session-scope on the server,
 *             dropped on shutdown or via atb_state_drop)
 *   - INLINE: blob travels over the socket as bytes; useful when
 *             client and server don't share a filesystem
 *
 * Pause state is preserved across atb_state_load_*: a paused
 * simulator stays paused after the load. Call atb_resume() to
 * resume execution.
 *
 * The atb_state_save/atb_state_load names without a suffix remain
 * for backward compatibility -- they are thin shims for the _path
 * variants.
 */
int atb_state_save(atb_client_t* c, const char* path);
int atb_state_load(atb_client_t* c, const char* path);

int atb_state_save_path(atb_client_t* c, const char* path);
int atb_state_save_slot(atb_client_t* c, const char* slot);

/*
 * Inline save: *out_blob is malloc()'d and contains the .altstate2
 * bytes; *out_len holds its size. Caller owns the buffer and must
 * free() it. The blob is byte-identical to a .altstate2 file.
 */
int atb_state_save_inline(atb_client_t* c,
                          unsigned char** out_blob,
                          size_t*         out_len);

int atb_state_load_path(atb_client_t* c, const char* path);
int atb_state_load_slot(atb_client_t* c, const char* slot);
int atb_state_load_inline(atb_client_t* c,
                          const unsigned char* blob,
                          size_t               blob_len);

/*
 * Drop one slot (slot != NULL) or every slot (slot == NULL).
 * Returns ATB_OK; the actual count removed is server-side and not
 * propagated through this thin C surface (parse the raw response
 * via atb_send / atb_recv if you need it).
 */
int atb_state_drop(atb_client_t* c, const char* slot);

/*
 * Phase 4 — rendering.
 *
 * atb_screenshot_inline() allocates *out_png via malloc() and
 * returns the PNG byte count via *out_len. Caller owns the buffer
 * and must free() it. Returns ATB_OK on success.
 *
 * atb_screenshot_path() writes the PNG to a file on the server-
 * side filesystem (useful when client and server share a disk).
 *
 * atb_rawscreen_inline() returns the raw XRGB8888 little-endian
 * buffer plus its dimensions. Pixel format: each 4-byte group is
 * (B, G, R, 0) in memory order. stride == width * 4. Caller owns
 * *out_pixels and must free() it.
 */
int atb_screenshot_inline(atb_client_t* c,
                          unsigned char** out_png, size_t* out_len,
                          unsigned int* out_w, unsigned int* out_h);
int atb_screenshot_path(atb_client_t* c, const char* path);

int atb_rawscreen_inline(atb_client_t* c,
                         unsigned char** out_pixels, size_t* out_len,
                         unsigned int* out_w, unsigned int* out_h);

/*
 * Phase 5a — debugger introspection.
 *
 * These commands have variable-shape JSON payloads. The C SDK
 * sends the command and leaves the response line in
 * atb_last_response() for the caller to parse. The scalar helpers
 * (atb_eval_expr) return the key datum directly.
 */
int atb_disasm(atb_client_t* c, unsigned int addr, unsigned int count);
int atb_history(atb_client_t* c, unsigned int count);
/* Set compact for columns + rows. fields accepts comma-separated names
 * or NULL. PC bounds are half-open, -1 omits either bound. */
int atb_history_ex(atb_client_t* c, unsigned int count, int compact,
		const char* fields, int pc_start, int pc_end);
int atb_eval_expr(atb_client_t* c, const char* expr, long* out_value);
int atb_callstack(atb_client_t* c, unsigned int count);
int atb_memmap(atb_client_t* c);
int atb_bank_info(atb_client_t* c);
int atb_cart_info(atb_client_t* c);
int atb_pmg(atb_client_t* c);
int atb_audio_state(atb_client_t* c);

/*
 * Phase 5b — breakpoints, symbols, memsearch, profiler, verifier.
 */

int atb_bp_set(atb_client_t* c, unsigned int addr,
               const char* condition /* NULL for unconditional */,
               unsigned int* out_id);
int atb_bp_clear(atb_client_t* c, unsigned int id);
int atb_bp_clear_all(atb_client_t* c);
int atb_bp_list(atb_client_t* c);

/* mode: "r" | "w" | "rw" — rw creates two breakpoints and returns
 * both ids in the JSON response. */
int atb_watch_set(atb_client_t* c, unsigned int addr, const char* mode);

int atb_sym_load(atb_client_t* c, const char* path, unsigned int* out_module_id);
int atb_sym_resolve(atb_client_t* c, const char* name, unsigned int* out_addr);
int atb_sym_lookup(atb_client_t* c, unsigned int addr, const char* flags);

/*
 * Linear memory search. `pattern` / `pattern_len` are raw bytes;
 * the SDK hex-encodes them on the wire. `start`/`end` bound the
 * search window (0..0x10000).
 */
int atb_memsearch(atb_client_t* c, const unsigned char* pattern,
                  size_t pattern_len,
                  unsigned int start, unsigned int end);

/* Search one page of up to limit matches (1..1024). Pass *next_start
 * as the next start address until it is zero (no more matches). */
int atb_memsearch_page(atb_client_t* c, const unsigned char* pattern,
		size_t pattern_len, unsigned int start, unsigned int end,
		unsigned int limit, unsigned int* next_start);

/* mode: "insns" | "functions" | "callgraph" | "basicblock" */
int atb_profile_start(atb_client_t* c, const char* mode);
int atb_profile_stop(atb_client_t* c);
int atb_profile_status(atb_client_t* c);
int atb_profile_dump(atb_client_t* c, unsigned int top);
int atb_profile_dump_tree(atb_client_t* c);
/* Pass -1 to omit the session guard. Only restart an active Bridge
 * capture when deliberately discarding its samples. */
int atb_profile_start_ex(atb_client_t* c, const char* mode, int restart,
		long long session_id);
int atb_profile_stop_ex(atb_client_t* c, long long session_id);
int atb_profile_dump_ex(atb_client_t* c, unsigned int top, long long session_id);
int atb_profile_dump_tree_ex(atb_client_t* c, long long session_id);

/* Set verifier flag bitmask. Pass 0 to disable. */
int atb_verifier_set(atb_client_t* c, unsigned int flags);
int atb_verifier_status(atb_client_t* c);

/*
 * Most recent error message (server-side or client-side). Never NULL;
 * empty string when no error. Owned by the client.
 */
const char* atb_last_error(const atb_client_t* c);

/*
 * Most recent raw response line, including the leading "{" but
 * without the trailing newline. Owned by the client; valid until the
 * next call.
 */
const char* atb_last_response(const atb_client_t* c);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* ALTIRRA_BRIDGE_H */
