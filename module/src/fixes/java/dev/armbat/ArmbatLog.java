// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.util.Log;

/**
 * The container app's log (ArmbatLog.kt) as the files both modes build see
 * it, for the root module: there the game's process has only logcat.
 */
final class ArmbatLog {
    static final ArmbatLog INSTANCE = new ArmbatLog();

    private ArmbatLog() {
    }

    void i(String tag, String message) {
        Log.i(tag, message);
    }

    void w(String tag, String message) {
        Log.w(tag, message);
    }
}
