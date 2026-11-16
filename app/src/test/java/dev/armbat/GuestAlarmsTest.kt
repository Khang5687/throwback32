// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.AlarmManager
import android.content.Context
import org.junit.After
import org.junit.Assert.assertThrows
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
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
    private val alarms = RuntimeEnvironment.getApplication().getSystemService(Context.ALARM_SERVICE) as AlarmManager

    @After
    fun tearDown() {
        GuestAlarms.targetSdk = 0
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
}
