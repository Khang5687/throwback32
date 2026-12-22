// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationManager
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.os.Looper
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.util.concurrent.TimeUnit

/**
 * An archive whose last activity is gone keeps its process while one of its
 * services is in the foreground, and for the platform's minute after that;
 * VLC was ended half a second after its last activity, before its player
 * service had started.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestForegroundTest {
    private val context = RuntimeEnvironment.getApplication()
    private val manager = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
    private val foreground = GuestForeground { manager }
    private var screenless = true
    private var hides = true
    private var ended = 0
    private val background = GuestBackground(foreground, { screenless }, { hides })

    private fun play() = foreground.set(
        PLAYER,
        3,
        Notification.Builder(context, "c").setSmallIcon(android.R.drawable.ic_media_play).build(),
        0,
    )

    private fun keep() = background.keep { ended++ }

    private fun pass(seconds: Long) = shadowOf(Looper.getMainLooper()).idleFor(seconds, TimeUnit.SECONDS)

    @Test
    fun withoutAForegroundServiceTheSessionEndsAtOnce() {
        assertFalse(keep())

        play()
        foreground.set(PLAYER, 0, null, Service.STOP_FOREGROUND_REMOVE)
        assertFalse(keep())
    }

    @Test
    fun aPlayingServiceKeepsTheSessionAndAMinuteMore() {
        play()
        assertTrue(keep())
        pass(600)
        assertEquals(0, ended)

        foreground.set(PLAYER, 0, null, 0)
        pass(50)
        assertEquals(0, ended)
        // Played on from its notification: the minute starts over.
        play()
        pass(600)
        assertEquals(0, ended)

        foreground.ended(PLAYER)
        pass(59)
        assertEquals(0, ended)
        pass(2)
        assertEquals(1, ended)
        pass(600)
        assertEquals(1, ended)
    }

    @Test
    fun aPromisedServiceHasTimeToStart() {
        foreground.promise(PLAYER)
        assertTrue(keep())
        pass(5)
        play()
        pass(600)
        assertEquals(0, ended)
    }

    @Test
    fun aBrokenPromiseEndsTheSession() {
        foreground.promise(PLAYER)
        assertTrue(keep())
        pass(61)
        assertEquals(1, ended)
    }

    @Test
    fun comingBackAsksForAScreenOnce() {
        play()
        assertTrue(keep())

        assertTrue(background.returned())
        assertFalse(background.returned())
        foreground.ended(PLAYER)
        pass(600)
        assertEquals(0, ended)
    }

    @Test
    fun anActivityTheServiceOpenedEndsTheWait() {
        play()
        assertTrue(keep())
        screenless = false
        foreground.ended(PLAYER)
        pass(600)
        assertEquals(0, ended)
        assertFalse(background.returned())
    }

    @Test
    fun aTaskThatCannotBeHiddenEnds() {
        hides = false
        play()
        assertFalse(keep())
    }

    @Test
    fun theNotificationFollowsTheService() {
        val shown = shadowOf(manager)
        play()
        assertTrue(shown.getNotification(3).flags and Notification.FLAG_ONGOING_EVENT != 0)

        // stopForeground(false) leaves it until the service is destroyed.
        foreground.set(PLAYER, 0, null, 0)
        assertNotNull(shown.getNotification(3))
        foreground.ended(PLAYER)
        assertNull(shown.getNotification(3))

        play()
        foreground.set(PLAYER, 0, null, Service.STOP_FOREGROUND_DETACH)
        foreground.ended(PLAYER)
        assertNotNull(shown.getNotification(3))
    }

    private companion object {
        val PLAYER = ComponentName("org.videolan.vlc", "org.videolan.vlc.PlaybackService")
    }
}
