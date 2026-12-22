// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.view.View
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.concurrent.atomic.AtomicBoolean

/** A game that stays alive behind the library: when it may run, what a tap does, and what the way back costs. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestPresenceTest {
    private var time = 1_000L
    private val presence = GuestPresence { time }

    private fun open() {
        presence.hostStarted(alive = false)
        presence.hostResumed()
    }

    private fun leave() {
        presence.hostPaused()
        presence.hostStopped()
    }

    @Test
    fun theLibraryStopsTheGameUntilThePlayerGoesBack() {
        open()
        assertTrue(presence.front)

        assertTrue(presence.cover())
        assertFalse(presence.visible)
        // Out of the container and in again: still the library.
        leave()
        presence.hostStarted(alive = true)
        presence.hostResumed()
        assertFalse(presence.visible)
        assertFalse(presence.front)
        assertTrue(presence.libraryInFront)

        assertTrue(presence.uncover())
        assertTrue(presence.front)
    }

    @Test
    fun aGameWhoseLoadingEndsAfterThePlayerLeftMayNotStart() {
        open()
        leave()
        assertFalse(presence.visible)
        assertFalse(presence.front)
        assertFalse(presence.libraryInFront)
    }

    @Test
    fun aTapIsTimedToTheGamesResumeOnce() {
        open()
        presence.cover()
        time += 5_000
        presence.ask()
        presence.uncover()
        time += 80
        assertEquals(80L, presence.returned())
        assertNull(presence.returned())
    }

    @Test
    fun recentsIsTimedFromTheContainersStart() {
        open()
        leave()
        time += 60_000
        presence.hostStarted(alive = true)
        time += 30
        presence.hostResumed()
        assertEquals(30L, presence.returned())
    }

    @Test
    fun aFirstStartAndALibraryVisitAreNoReturn() {
        open()
        assertNull(presence.returned())
        leave()
        // Its icon: the container starts, then learns that it is to show the library.
        presence.hostStarted(alive = true)
        presence.cover()
        presence.hostResumed()
        assertNull(presence.returned())
        // Asked for, but the player left before the game was back.
        presence.ask()
        presence.uncover()
        leave()
        time += 60_000
        presence.hostStarted(alive = true)
        time += 20
        assertEquals(20L, presence.returned())
    }

    @Test
    fun onlyTheLiveGameIsResumedAndAUsedProcessStartsNothing() {
        fun choose(alive: String?, used: Boolean) = GuestPresence.choose(alive, used, "a.apk")
        assertEquals(GuestPresence.Choice.START, choose(null, used = false))
        assertEquals(GuestPresence.Choice.RESUME, choose("a.apk", used = true))
        assertEquals(GuestPresence.Choice.SWITCH, choose("b.apk", used = true))
        // A launch that failed half way leaves a world nobody can use.
        assertEquals(GuestPresence.Choice.SWITCH, choose(null, used = true))
    }

    @Test
    fun aCoveredFrameStaysHiddenWhenTheContainersWindowReturns() {
        val host = Robolectric.buildActivity(Activity::class.java).setup().get()
        val seen = ArrayList<Int>()
        val view = object : View(host) {
            override fun onWindowVisibilityChanged(visibility: Int) {
                super.onWindowVisibilityChanged(visibility)
                seen += visibility
            }
        }
        val frame = GuestLauncher.GuestFrame(host, 720, 1280, host)
        frame.addView(view)
        host.setContentView(frame)
        seen.clear()

        frame.cover()
        assertEquals(listOf(View.GONE), seen)
        assertTrue(view.isAttachedToWindow)
        host.window.decorView.dispatchWindowVisibilityChanged(View.GONE)
        host.window.decorView.dispatchWindowVisibilityChanged(View.VISIBLE)
        assertFalse(View.VISIBLE in seen)

        frame.uncover()
        host.window.decorView.dispatchWindowVisibilityChanged(View.VISIBLE)
        assertEquals(View.VISIBLE, seen.last())
        assertEquals(View.VISIBLE, frame.visibility)
    }

    @Test
    fun aSaveAppliedJustBeforeTheProcessEndsIsWritten() {
        // Robolectric's preferences write at once, so the write is queued as apply() does it: with the 100 ms delay.
        val written = AtomicBoolean()
        Class.forName("android.app.QueuedWork").getDeclaredMethod("queue", Runnable::class.java, Boolean::class.java)
            .apply { isAccessible = true }
            .invoke(null, Runnable { written.set(true) }, true)
        assertFalse(written.get())

        GuestLauncher.flushPreferences()
        assertTrue(written.get())
    }
}
