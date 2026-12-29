// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.CRC32;

/**
 * Asphalt 8's own frame limit: "FPSLimit" in GameOptions.jpk, a zip with one
 * stored entry that the game downloads into its external files. Setting it
 * changes one digit and the two checksums, so there and back gives the same
 * bytes. A file of any other shape stays as it is. In Java and without the
 * container's classes, because the root module runs this file too
 * (module/src/fixes).
 */
final class FpsLimit {
    static final String PACKAGE = "com.gameloft.android.ANMP.GloftA8HM";
    static final String FILE = "GameOptions.jpk";
    /** The game's own limit, and the one the switch offers. */
    static final int OWN = 30;
    static final int HIGH = 60;

    private static final byte[] ENTRY = "GameOptions.json".getBytes(StandardCharsets.US_ASCII);
    // The setting's name, its value, its label. The game's file is 124 KB.
    private static final Pattern SETTING = Pattern.compile("\"FPSLimit\",\\s*(30|60)\\.0,\\s*\"FPSLimit\",");
    private static final long MOST = 4 << 20;

    private FpsLimit() {
    }

    /** Puts the bytes into a new file; a test cuts it short. */
    interface Writer {
        void write(File file, byte[] bytes) throws IOException;
    }

    /**
     * Sets the limit in {@code file} to {@code fps}, {@link #OWN} or
     * {@link #HIGH}; any other value means the switch was never touched.
     * Returns what happened, for the log, or null for nothing to say.
     */
    static String set(File file, int fps) {
        return set(file, fps, FpsLimit::write);
    }

    /** Whether the limit in {@code file} is {@code fps} now. */
    static boolean has(File file, int fps) {
        return already(fps).equals(set(file, fps, (next, bytes) -> {
            throw new IOException("only looked at");
        }));
    }

    private static String already(int fps) {
        return "FPSLimit already " + fps;
    }

    static String set(File file, int fps, Writer writer) {
        if (fps != OWN && fps != HIGH) {
            return null;
        }
        if (!file.isFile()) {
            return "no " + file.getName() + " yet";
        }
        try {
            if (file.length() > MOST) {
                return left(file, "too large");
            }
            byte[] bytes = Files.readAllBytes(file.toPath());
            ByteBuffer zip = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
            // End record, no comment: one entry, its directory right before this record.
            int end = bytes.length - 22;
            if (end < 0 || zip.getInt(end) != 0x06054b50 || zip.getInt(end + 4) != 0
                    || zip.getInt(end + 8) != 0x00010001 || zip.getShort(end + 20) != 0) {
                return left(file, "not a zip with one entry");
            }
            long length = unsigned(zip.getInt(end + 12));
            long at = unsigned(zip.getInt(end + 16));
            if (length < 46 + ENTRY.length || at + length != end) {
                return left(file, "its directory does not add up");
            }
            int central = (int) at;
            long size = unsigned(zip.getInt(central + 20));
            // Only the flag for a UTF-8 name may be set, and the entry is stored.
            if (zip.getInt(central) != 0x02014b50 || (zip.getShort(central + 8) & ~0x800) != 0
                    || zip.getShort(central + 10) != 0 || unsigned(zip.getInt(central + 24)) != size
                    || unsigned(zip.getShort(central + 28)) != ENTRY.length
                    || 46L + ENTRY.length + unsigned(zip.getShort(central + 30))
                            + unsigned(zip.getShort(central + 32)) != length
                    || zip.getShort(central + 34) != 0 || zip.getInt(central + 42) != 0
                    || !named(bytes, central + 46)) {
                return left(file, "not one stored GameOptions.json");
            }
            // The local header, the data, then the directory: nothing else.
            long data = 30L + ENTRY.length + (at < 30 ? 0 : unsigned(zip.getShort(28)));
            if (data + size != at || zip.getInt(0) != 0x04034b50 || (zip.getShort(6) & ~0x800) != 0
                    || zip.getShort(8) != 0 || zip.getInt(14) != zip.getInt(central + 16)
                    || zip.getInt(18) != zip.getInt(central + 20) || zip.getInt(22) != zip.getInt(central + 24)
                    || unsigned(zip.getShort(26)) != ENTRY.length || !named(bytes, 30)) {
                return left(file, "its two headers do not agree");
            }
            if (crc(bytes, (int) data, (int) size) != zip.getInt(central + 16)) {
                return left(file, "wrong checksum");
            }
            String json = new String(bytes, (int) data, (int) size, StandardCharsets.ISO_8859_1);
            Matcher setting = SETTING.matcher(json);
            if (!setting.find()) {
                return left(file, "no FPSLimit of 30 or 60");
            }
            int digit = (int) data + setting.start(1);
            int was = Integer.parseInt(setting.group(1));
            // Its name stands twice in the one setting; more would be a second one.
            int name = json.indexOf("\"FPSLimit\"");
            name = json.indexOf("\"FPSLimit\"", name + 1);
            if (json.indexOf("\"FPSLimit\"", name + 1) >= 0) {
                return left(file, "more than one FPSLimit");
            }
            if (was == fps) {
                return already(fps);
            }
            bytes[digit] = (byte) ('0' + fps / 10);
            int checksum = crc(bytes, (int) data, (int) size);
            zip.putInt(14, checksum);
            zip.putInt(central + 16, checksum);
            replace(file, bytes, writer);
            return "FPSLimit " + was + " -> " + fps;
        } catch (IOException error) {
            return left(file, error.toString());
        }
    }

    /** Puts {@code bytes} in the place of {@code file}: all of them, or the old file stays. */
    static void replace(File file, byte[] bytes) throws IOException {
        replace(file, bytes, FpsLimit::write);
    }

    private static void replace(File file, byte[] bytes, Writer writer) throws IOException {
        // Written whole beside the old file, then renamed over it: a cut leaves the old one.
        File next = File.createTempFile(file.getName(), ".tb32", file.getParentFile());
        try {
            writer.write(next, bytes);
            if (!next.renameTo(file)) {
                throw new IOException("rename failed");
            }
        } catch (IOException error) {
            next.delete();
            throw error;
        }
    }

    private static void write(File file, byte[] bytes) throws IOException {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(bytes);
            out.getFD().sync();
        }
    }

    private static String left(File file, String why) {
        return file.getName() + " left as it is: " + why;
    }

    private static boolean named(byte[] bytes, int at) {
        for (int i = 0; i < ENTRY.length; i++) {
            if (bytes[at + i] != ENTRY[i]) {
                return false;
            }
        }
        return true;
    }

    private static int crc(byte[] bytes, int at, int length) {
        CRC32 crc = new CRC32();
        crc.update(bytes, at, length);
        return (int) crc.getValue();
    }

    private static long unsigned(int value) {
        return value & 0xffffffffL;
    }

    private static long unsigned(short value) {
        return value & 0xffffL;
    }
}
