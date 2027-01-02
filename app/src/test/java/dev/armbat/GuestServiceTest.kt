// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.net.wifi.WifiManager
import android.os.Looper
import java.time.Duration
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.shadows.ShadowLog
import org.robolectric.shadows.ShadowWifiManager

/**
 * The guest's first code runs on the main thread, after GuestService has
 * called startForeground: a guest that holds that thread must not keep the
 * service from it (the platform ends the process when it never comes).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestServiceTest {
    @Implements(WifiManager.MulticastLock::class)
    class RefusingMulticast : ShadowWifiManager.ShadowMulticastLock() {
        @Implementation
        override fun acquire() {
            throw SecurityException("CHANGE_WIFI_MULTICAST_STATE")
        }
    }

    private val context = RuntimeEnvironment.getApplication()

    @After
    fun stop() {
        GuestService.stop(context)
    }

    @Test
    fun guestStartsOnceAfterTheServiceIsInTheForeground() {
        GuestService.start(context)
        var started = 0
        GuestService.whenForeground { started++ }
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals("guest code ran before startForeground", 0, started)

        val service = Robolectric.buildService(GuestService::class.java).create().startCommand(0, 1)
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(1, started)
        // The timeout that would have released it as well must not start the
        // guest a second time.
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(GuestService.FOREGROUND_WAIT_MS * 2))
        assertEquals(1, started)
        service.destroy()
    }

    @Test
    @Config(shadows = [RefusingMulticast::class])
    fun aPhoneThatRefusesTheMulticastLockStillStartsTheGuest() {
        GuestService.start(context)
        var started = 0
        GuestService.whenForeground { started++ }
        val service = Robolectric.buildService(GuestService::class.java).create()
        try {
            service.startCommand(0, 1)
            shadowOf(Looper.getMainLooper()).idle()
            assertEquals(1, started)
            assertEquals(1, ShadowLog.getLogsForTag("Armbat").count { "multicast" in it.msg })
        } finally {
            service.destroy()
        }
    }

    @Test
    fun aServiceThatNeverStartsDelaysTheGuestOnlyUntilTheTimeout() {
        GuestService.start(context)
        var started = 0
        GuestService.whenForeground { started++ }
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(GuestService.FOREGROUND_WAIT_MS - 1))
        assertEquals(0, started)
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(2))
        assertEquals(1, started)
    }

    /** Android hands the swipe to a new, empty process when the game's ended before it took the call. */
    @Test
    fun aSwipeEndsTheServiceOnlyWhereNoGameRuns() {
        val service = Robolectric.buildService(GuestService::class.java).create()
        service.get().onTaskRemoved(null)
        assertTrue("an empty process keeps the service", shadowOf(service.get()).isStoppedBySelf)

        GuestService.start(context)
        val running = Robolectric.buildService(GuestService::class.java).create().startCommand(0, 1)
        running.get().onTaskRemoved(null)
        assertFalse("the game's own callbacks come first", shadowOf(running.get()).isStoppedBySelf)
        running.destroy()
    }

    @Test
    fun aGuestGivenUpWhileWaitingIsNotStarted() {
        GuestService.start(context)
        var started = 0
        GuestService.whenForeground { started++ }
        GuestService.stop(context)
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(GuestService.FOREGROUND_WAIT_MS * 2))
        assertEquals(0, started)
    }
}
