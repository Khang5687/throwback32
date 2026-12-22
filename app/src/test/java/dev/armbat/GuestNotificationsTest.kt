// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationManager
import android.content.Context
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * A pre-26 archive's notification without a channel is shown on a phone (the
 * platform's default channel) and was dropped for the container; Netflix
 * (target 25) hit it in the top-50 sweep. A newer archive keeps the
 * platform's answer.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestNotificationsTest {
    private val context = RuntimeEnvironment.getApplication()
    private val manager = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager

    @After
    fun tearDown() {
        GuestAlarms.targetSdk = 0
    }

    @Suppress("DEPRECATION")
    private fun channelless(): Notification =
        Notification.Builder(context).setContentTitle("t").setSmallIcon(android.R.drawable.ic_dialog_info).build()

    @Test
    fun preApi26NotificationGetsTheDefaultChannel() {
        GuestAlarms.targetSdk = 25

        GuestNotifications.notify(manager, "tag", 7, channelless())

        val posted = shadowOf(manager).getNotification("tag", 7)
        assertEquals(GuestNotifications.DEFAULT_CHANNEL, posted.channelId)
        assertNotNull(manager.getNotificationChannel(GuestNotifications.DEFAULT_CHANNEL))
    }

    @Test
    fun api26NotificationWithoutChannelIsLeftAlone() {
        GuestAlarms.targetSdk = 26

        GuestNotifications.notify(manager, 7, channelless())

        assertNull(shadowOf(manager).getNotification(7).channelId)
        assertNull(manager.getNotificationChannel(GuestNotifications.DEFAULT_CHANNEL))
    }

    /** The container's own foreground notification has id 1, and its Close button with it. */
    @Test
    fun archivesNotificationOneLeavesTheContainersAlone() {
        val own = channelless()
        manager.notify(1, own)

        GuestNotifications.notify(manager, 1, channelless())
        assertEquals(own, shadowOf(manager).getNotification(1))
        assertNotNull(shadowOf(manager).getNotification(GuestNotifications.ARCHIVE_TAG, 1))

        GuestNotifications.cancel(manager, 1)
        assertEquals(own, shadowOf(manager).getNotification(1))
        assertNull(shadowOf(manager).getNotification(GuestNotifications.ARCHIVE_TAG, 1))
    }
}
