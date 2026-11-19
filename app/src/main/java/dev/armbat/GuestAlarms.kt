// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AlarmManager
import android.app.PendingIntent
import android.os.Build
import android.os.Build.VERSION_CODES

/**
 * Where a guest's AlarmManager calls that depend on the target SDK land.
 *
 * The guest's AlarmManager is the container's, and the platform judges every
 * such call by the process's target SDK, which is the container's, not the
 * archive's. [GuestDex] redirects the archive's call sites here, the receiver
 * first, and the answer is the one the archive gets on a phone.
 *
 * cancel(null): the platform throws only for applications that target API
 * 24 or later. Older ones get a log line and nothing else. Instagram 10.5
 * (target 23) cancels `getBroadcast(..., FLAG_NO_CREATE)`, which is null until
 * it has set its first alarm, in its first onResume.
 *
 * Exact alarms with a PendingIntent (setExact, setExactAndAllowWhileIdle,
 * setAlarmClock): an application that targets below 31 sets them freely; from
 * 31 on it needs SCHEDULE_EXACT_ALARM (granted by default below 33, denied by
 * default from 33) or, from 33, USE_EXACT_ALARM; without one the platform
 * throws SecurityException (AlarmManagerService.setImpl). 28 of the top-50
 * archives target below 31 and reference these methods; until now each such
 * call met the container's SecurityException. The listener forms need no permission
 * and are not redirected.
 */
object GuestAlarms {

    private const val TAG = "Armbat"
    private const val SCHEDULE_EXACT_ALARM = "android.permission.SCHEDULE_EXACT_ALARM"
    private const val USE_EXACT_ALARM = "android.permission.USE_EXACT_ALARM"

    /** The archive's target SDK, set at launch; 0 before that. */
    @Volatile
    var targetSdk: Int = 0

    /** The permissions the archive's manifest asks for, set at launch. */
    @Volatile
    var requestedPermissions: Set<String> = emptySet()

    /**
     * Whether the archive may set an exact alarm, as AlarmManagerService
     * decides for a fresh install. SCHEDULE_EXACT_ALARM from target 33 is the
     * user's grant on a phone; the archive is not installed, so nobody granted
     * it, which is the state a fresh install starts in.
     */
    internal fun exactAllowed(): Boolean {
        val target = targetSdk
        val requested = requestedPermissions
        return when {
            target in 1 until VERSION_CODES.S -> true
            target >= VERSION_CODES.TIRAMISU && USE_EXACT_ALARM in requested -> true
            target in VERSION_CODES.S until VERSION_CODES.TIRAMISU && SCHEDULE_EXACT_ALARM in requested -> true
            else -> false
        }
    }

    private fun requireExact() {
        if (!exactAllowed()) {
            // The platform's message, naming the package the guest knows as its own.
            throw SecurityException(
                "Caller ${GuestProcess.guestPackage} needs to hold $SCHEDULE_EXACT_ALARM or " +
                    "$USE_EXACT_ALARM to set exact alarms.",
            )
        }
    }

    @JvmStatic
    fun canScheduleExactAlarms(manager: AlarmManager): Boolean = exactAllowed()

    @JvmStatic
    fun setExact(manager: AlarmManager, type: Int, triggerAtMillis: Long, operation: PendingIntent) {
        requireExact()
        manager.setExact(type, triggerAtMillis, operation)
    }

    @JvmStatic
    fun setExactAndAllowWhileIdle(manager: AlarmManager, type: Int, triggerAtMillis: Long, operation: PendingIntent) {
        requireExact()
        manager.setExactAndAllowWhileIdle(type, triggerAtMillis, operation)
    }

    @JvmStatic
    fun setAlarmClock(manager: AlarmManager, info: AlarmManager.AlarmClockInfo, operation: PendingIntent) {
        requireExact()
        manager.setAlarmClock(info, operation)
    }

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
