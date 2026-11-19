// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AlarmManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * AlarmManager.cancel(null) is a log line for an archive built for API 23 or
 * older and an exception for a newer one, whatever the container targets.
 * Instagram 10.5 (target 23) cancels a null PendingIntent in its first
 * onResume.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestAlarmsTest {
    private val context = RuntimeEnvironment.getApplication()
    private val alarms = context.getSystemService(Context.ALARM_SERVICE) as AlarmManager
    private val operation = PendingIntent.getBroadcast(context, 0, Intent("t"), PendingIntent.FLAG_IMMUTABLE)

    @After
    fun tearDown() {
        GuestAlarms.targetSdk = 0
        GuestAlarms.requestedPermissions = emptySet()
    }

    @Test
    fun nullCancelIsAcceptedBelowApi24() {
        GuestAlarms.targetSdk = 23

        GuestAlarms.cancel(alarms, null)
    }

    @Test
    fun nullCancelThrowsFromApi24() {
        GuestAlarms.targetSdk = 24

        assertThrows(NullPointerException::class.java) { GuestAlarms.cancel(alarms, null) }
    }

    /** A pre-31 archive needs no permission; 28 of the top-50 set such alarms. */
    @Test
    fun exactAlarmBelowApi31IsSetWithoutPermission() {
        GuestAlarms.targetSdk = 28

        GuestAlarms.setExactAndAllowWhileIdle(alarms, AlarmManager.RTC_WAKEUP, 1000L, operation)

        assertTrue(GuestAlarms.canScheduleExactAlarms(alarms))
        assertEquals(1, shadowOf(alarms).scheduledAlarms.size)
    }

    @Test
    fun scheduleExactAlarmIsGrantedOnlyBelowApi33() {
        GuestAlarms.requestedPermissions = setOf("android.permission.SCHEDULE_EXACT_ALARM")
        GuestAlarms.targetSdk = 32
        assertTrue(GuestAlarms.canScheduleExactAlarms(alarms))

        GuestAlarms.targetSdk = 33
        assertFalse(GuestAlarms.canScheduleExactAlarms(alarms))
        assertThrows(SecurityException::class.java) {
            GuestAlarms.setExact(alarms, AlarmManager.RTC_WAKEUP, 1000L, operation)
        }
        assertEquals(0, shadowOf(alarms).scheduledAlarms.size)
    }

    @Test
    fun useExactAlarmCountsFromApi33() {
        GuestAlarms.requestedPermissions = setOf("android.permission.USE_EXACT_ALARM")
        GuestAlarms.targetSdk = 31
        assertFalse(GuestAlarms.canScheduleExactAlarms(alarms))

        GuestAlarms.targetSdk = 34
        GuestAlarms.setAlarmClock(alarms, AlarmManager.AlarmClockInfo(1000L, null), operation)
        assertEquals(1, shadowOf(alarms).scheduledAlarms.size)
    }
}
