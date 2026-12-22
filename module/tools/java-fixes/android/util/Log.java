// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.util;

/** Android's class of this name, for a JVM on the PC (java-fixes-test.sh). */
public final class Log {
    private Log() {
    }

    public static int i(String tag, String message) {
        System.out.println("    I " + tag + ": " + message);
        return 0;
    }

    public static int w(String tag, String message) {
        System.out.println("    W " + tag + ": " + message);
        return 0;
    }
}
