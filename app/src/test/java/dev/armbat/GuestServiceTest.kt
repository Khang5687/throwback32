// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Looper
import java.time.Duration
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * The guest's first code runs on the main thread, after GuestService has
 * called startForeground: a guest that holds that thread must not keep the
 * service from it (the platform ends the process when it never comes).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestServiceTest {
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
    fun aServiceThatNeverStartsDelaysTheGuestOnlyUntilTheTimeout() {
        GuestService.start(context)
        var started = 0
        GuestService.whenForeground { started++ }
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(GuestService.FOREGROUND_WAIT_MS - 1))
        assertEquals(0, started)
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(2))
        assertEquals(1, started)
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
