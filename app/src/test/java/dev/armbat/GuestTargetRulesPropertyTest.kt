// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Intent
import android.content.res.Resources
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import kotlin.random.Random

/** Rules Android picks by an app's target SDK are picked by the archive's, not the container's 36. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestTargetRulesPropertyTest {
    private val app = RuntimeEnvironment.getApplication()
    private val notifications = app.getSystemService(NotificationManager::class.java)
    private val alarms = app.getSystemService(AlarmManager::class.java)

    @After
    fun reset() {
        GuestAlarms.targetSdk = 0
        GuestAlarms.requestedPermissions = emptySet()
    }

    /** Exact alarms: free below target 31, SCHEDULE_EXACT_ALARM at 31 and 32, only USE_EXACT_ALARM for a fresh install from 33. */
    @Test
    fun exactAlarmsFollowTheTargetSdk() = forAll(1000) { random ->
        val target = random.nextInt(9, 37)
        val asked = listOf("SCHEDULE_EXACT_ALARM", "USE_EXACT_ALARM", "INTERNET").filter { random.nextBoolean() }
        GuestAlarms.targetSdk = target
        GuestAlarms.requestedPermissions = asked.map { "android.permission.$it" }.toSet()
        val allowed = target < 31 || "SCHEDULE_EXACT_ALARM" in asked && target < 33 || "USE_EXACT_ALARM" in asked && target >= 33
        assertEquals("target $target asks $asked", allowed, GuestAlarms.canScheduleExactAlarms(alarms))
        val operation = PendingIntent.getBroadcast(app, random.nextInt(3), Intent("tick"), PendingIntent.FLAG_IMMUTABLE)
        val time = random.nextLong(1, 100_000)
        val refused = try {
            when (random.nextInt(3)) {
                0 -> GuestAlarms.setExact(alarms, AlarmManager.RTC, time, operation)
                1 -> GuestAlarms.setExactAndAllowWhileIdle(alarms, AlarmManager.RTC_WAKEUP, time, operation)
                else -> GuestAlarms.setAlarmClock(alarms, AlarmManager.AlarmClockInfo(time, null), operation)
            }
            false
        } catch (error: SecurityException) {
            true
        }
        assertEquals("target $target asks $asked", !allowed, refused)
        val set = shadowOf(alarms).scheduledAlarms
        assertEquals(if (allowed) listOf(time) else emptyList<Long>(), set.map { it.triggerAtTime })
        GuestAlarms.cancel(alarms, operation)
        assertEquals("cancelled", 0, shadowOf(alarms).scheduledAlarms.size)
        // cancel(null): a log line below target 24, an exception from there.
        val thrown = try {
            GuestAlarms.cancel(alarms, null)
            false
        } catch (error: NullPointerException) {
            true
        }
        assertEquals("cancel(null), target $target", target >= 24, thrown)
    }

    /** The archive's notifications beside the container's own, which has the id 1 and no tag, against a plain map. */
    private fun notes(random: Random, cancelByTag: Boolean) {
        notifications.cancelAll()
        val model = HashMap<Pair<String?, Int>, String>()
        val target = random.nextInt(16, 34)
        GuestAlarms.targetSdk = target
        notifications.createNotificationChannel(NotificationChannel("own", "Own", NotificationManager.IMPORTANCE_LOW))
        notifications.notify(1, Notification.Builder(app, "container").setContentTitle("container").build())
        repeat(random.nextInt(1, 12)) { step ->
            val id = random.nextInt(4)
            val tag = listOf(null, "news", "").random(random)
            when (random.nextInt(4)) {
                0 -> {
                    GuestNotifications.cancel(notifications, id)
                    model.remove(null to id)
                }
                1 -> if (cancelByTag || tag != null) {
                    cancel(tag, id)
                    model.remove(tag to id)
                }
                else -> {
                    val channel = if (random.nextBoolean()) "own" else null
                    @Suppress("DEPRECATION")
                    val made = (if (channel == null) Notification.Builder(app) else Notification.Builder(app, channel)).setContentTitle("n$step").build()
                    if (tag == null) GuestNotifications.notify(notifications, id, made) else GuestNotifications.notify(notifications, tag, id, made)
                    model[tag to id] = "n$step"
                    if (channel == null && target < 26) {
                        assertNotNull("target $target: an existing channel", notifications.getNotificationChannel(made.channelId ?: "none"))
                    } else {
                        assertEquals("target $target keeps its own", channel, made.channelId)
                    }
                }
            }
            val shown = notifications.activeNotifications.map { it.notification.extras.getString(Notification.EXTRA_TITLE) }
            assertEquals("target $target, expected $model", (model.values + "container").sorted(), shown.map { it!! }.sorted())
        }
    }

    /** The archive's cancel(tag, id) as its rewritten code calls it: ours when there is one, else the platform's. */
    private fun cancel(tag: String?, id: Int) {
        val ours = GuestNotifications::class.java.methods.firstOrNull { it.name == "cancel" && it.parameterCount == 3 }
        if (ours != null) ours.invoke(null, notifications, tag, id) else notifications.cancel(tag, id)
    }

    @Test
    fun theArchivesNotificationsAreItsOwn() = forAll(300) { random -> notes(random, cancelByTag = false) }

    /** cancel(null, id) is cancel(id). */
    @Test
    fun cancelWithNoTagIsCancelById() = forAll(300) { random -> notes(random, cancelByTag = true) }

    /** An activity without a theme gets the one the platform picks for its target. */
    @Test
    fun theDefaultThemeIsThePlatforms() {
        val select = Resources::class.java.getMethod("selectDefaultTheme", Int::class.javaPrimitiveType, Int::class.javaPrimitiveType)
        forAll(200) { random ->
            val target = random.nextInt(1, 37)
            assertEquals("target $target", select.invoke(null, 0, target), GuestLauncher.defaultTheme(target))
        }
    }
}
