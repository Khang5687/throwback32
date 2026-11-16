// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.AlarmManager
import android.app.PendingIntent
import android.os.Build

/**
 * Where a guest's AlarmManager.cancel(PendingIntent) lands.
 *
 * The platform throws on cancel(null) only for applications that target API
 * 24 or later. Older ones get a log line and nothing else. The guest's
 * AlarmManager is the container's, built with the container's target SDK, so
 * an archive built for an older one died on a call its platform accepts.
 * Instagram 10.5 (target 23) cancels `getBroadcast(..., FLAG_NO_CREATE)`,
 * which is null until it has set its first alarm, in its first onResume.
 *
 * [GuestDex] redirects the archive's call sites here, the receiver first.
 */
object GuestAlarms {

    private const val TAG = "Armbat"

    /** The archive's target SDK, set at launch; 0 before that. */
    @Volatile
    var targetSdk: Int = 0

    @JvmStatic
    fun cancel(manager: AlarmManager, operation: PendingIntent?) {
        if (operation == null) {
            if (targetSdk in 1 until Build.VERSION_CODES.N) {
                // The platform's own answer for such an archive.
                ArmbatLog.w(TAG, "alarms: cancel() called with a null PendingIntent")
                return
            }
            // ... and for every other one.
            throw NullPointerException("cancel() called with a null PendingIntent")
        }
        manager.cancel(operation)
    }
}
