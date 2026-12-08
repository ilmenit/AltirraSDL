package org.altirra.app;

import android.app.ApplicationExitInfo;
import android.os.Build;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

/** Reads the crashing thread's backtrace from Android's tombstone protobuf. */
@android.annotation.TargetApi(Build.VERSION_CODES.S)
final class NativeCrashTrace {
    private static final int MAX_TOMBSTONE_BYTES = 1024 * 1024;
    private static final int MAX_FRAMES = 24;

    private NativeCrashTrace() {}

    static void append(ApplicationExitInfo exit, StringBuilder report) {
        try (InputStream stream = exit.getTraceInputStream()) {
            if (stream == null) {
                return;
            }
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            byte[] chunk = new byte[8192];
            while (output.size() < MAX_TOMBSTONE_BYTES) {
                int count = stream.read(chunk, 0,
                        Math.min(chunk.length, MAX_TOMBSTONE_BYTES - output.size()));
                if (count < 0) {
                    break;
                }
                output.write(chunk, 0, count);
            }
            appendFrames(ByteBuffer.wrap(output.toByteArray()), report);
        } catch (IOException | RuntimeException error) {
            Log.d("AltirraSDL", "Native backtrace unavailable", error);
        }
    }

    // Field numbers are from AOSP's debuggerd/proto/tombstone.proto.
    // Skip registers, memory dumps, process command lines, and log buffers.
    private static void appendFrames(ByteBuffer tombstone, StringBuilder report) throws IOException {
        int crashingTid = findCrashingTid(tombstone.duplicate());
        if (crashingTid == 0) {
            return;
        }
        ByteBuffer thread = null;
        ByteBuffer guestThread = null;
        while (tombstone.hasRemaining()) {
            long tag = varint(tombstone);
            if (tag == ((16 << 3) | 2) || tag == ((25 << 3) | 2)) {
                ByteBuffer entry = message(tombstone);
                int tid = 0;
                ByteBuffer value = null;
                while (entry.hasRemaining()) {
                    long entryTag = varint(entry);
                    if (entryTag == (1 << 3)) {
                        tid = (int) varint(entry);
                    } else if (entryTag == ((2 << 3) | 2)) {
                        value = message(entry);
                    } else {
                        skip(entry, entryTag);
                    }
                }
                if (tid == crashingTid) {
                    if (tag == ((16 << 3) | 2)) {
                        thread = value;
                    } else {
                        guestThread = value;
                    }
                }
            } else {
                try {
                    skip(tombstone, tag);
                } catch (IOException truncated) {
                    break; // The capped tail may end inside a large field.
                }
            }
        }
        if (guestThread != null) {
            appendThread(guestThread, "Translated backtrace", report);
        }
        if (thread != null) {
            appendThread(thread, "Native backtrace", report);
        }
    }

    private static int findCrashingTid(ByteBuffer tombstone) throws IOException {
        while (tombstone.hasRemaining()) {
            long tag = varint(tombstone);
            if (tag == (6 << 3)) {
                return (int) varint(tombstone);
            }
            skip(tombstone, tag);
        }
        return 0;
    }

    private static void appendThread(ByteBuffer thread, String heading, StringBuilder report)
            throws IOException {
        int index = 0;
        while (thread.hasRemaining() && index < MAX_FRAMES) {
            long tag = varint(thread);
            if (tag == ((4 << 3) | 2)) {
                if (index == 0) {
                    report.append('\n').append(heading).append(":\n");
                }
                appendFrame(message(thread), report, index++);
            } else {
                skip(thread, tag);
            }
        }
    }

    private static void appendFrame(ByteBuffer frame, StringBuilder report, int index)
            throws IOException {
        long offset = 0;
        String file = "?";
        String function = "";
        String build = "";
        while (frame.hasRemaining()) {
            long tag = varint(frame);
            if (tag == (1 << 3)) {
                offset = varint(frame);
            } else if (tag == ((4 << 3) | 2)) {
                function = string(frame);
            } else if (tag == ((6 << 3) | 2)) {
                file = new File(string(frame)).getName();
            } else if (tag == ((8 << 3) | 2)) {
                build = string(frame);
            } else {
                skip(frame, tag);
            }
        }
        report.append('#').append(index).append(" pc ").append(Long.toHexString(offset))
                .append(' ').append(file);
        if (!function.isEmpty()) {
            report.append(" (").append(function).append(')');
        }
        if (!build.isEmpty()) {
            report.append(" [Build ID ").append(build).append(']');
        }
        report.append('\n');
    }

    private static long varint(ByteBuffer buffer) throws IOException {
        long value = 0;
        for (int shift = 0; shift < 64 && buffer.hasRemaining(); shift += 7) {
            int next = buffer.get() & 255;
            value |= (long) (next & 127) << shift;
            if (next < 128) {
                return value;
            }
        }
        throw new IOException("Malformed tombstone varint");
    }

    private static ByteBuffer message(ByteBuffer buffer) throws IOException {
        long length = varint(buffer);
        ByteBuffer slice = buffer.slice();
        advance(buffer, length);
        slice.limit((int) length);
        return slice;
    }

    private static String string(ByteBuffer buffer) throws IOException {
        ByteBuffer value = message(buffer);
        byte[] bytes = new byte[Math.min(256, value.remaining())];
        value.get(bytes);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    private static void skip(ByteBuffer buffer, long tag) throws IOException {
        switch ((int) (tag & 7)) {
            case 0: varint(buffer); break;
            case 1: advance(buffer, 8); break;
            case 2: advance(buffer, varint(buffer)); break;
            case 5: advance(buffer, 4); break;
            default: throw new IOException("Unknown tombstone wire type");
        }
    }

    private static void advance(ByteBuffer buffer, long count) throws IOException {
        if (count < 0 || count > buffer.remaining()) {
            throw new IOException("Truncated tombstone field");
        }
        buffer.position(buffer.position() + (int) count);
    }
}
