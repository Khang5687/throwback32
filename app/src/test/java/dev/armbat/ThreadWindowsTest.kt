// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.Dialog
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.os.Looper
import android.view.View
import android.view.WindowManager
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.android.controller.ActivityController
import org.robolectric.annotation.Config
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * The player leaves a game that has a window on a thread of its own, through
 * the platform's own setStoppedState, which Activity.performStop calls. The
 * game's thread waits for a surface, as The Blockheads' does, until the
 * activity is back.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class ThreadWindowsTest {
    private val lines = Collections.synchronizedList(ArrayList<String>())
    private val thread = HandlerThread("game-main").apply { start() }
    private val surface = CountDownLatch(1)
    private lateinit var game: ActivityController<Activity>
    private lateinit var windows: ThreadWindows
    private lateinit var dialog: Dialog

    @Before
    fun openWindow() {
        windows = threadWindows()
        game = Robolectric.buildActivity(Activity::class.java).setup()
        onGameThread { dialog = Dialog(game.get()).apply { setContentView(View(context)); show() } }
    }

    @After
    fun end() {
        surface.countDown()
        thread.quit()
    }

    private fun onGameThread(work: () -> Unit) {
        val done = CountDownLatch(1)
        Handler(thread.looper).post { work(); done.countDown() }
        assertTrue("the game's thread answers", done.await(20, TimeUnit.SECONDS))
    }

    private val root: View get() = dialog.window!!.decorView

    private val platform = Class.forName("android.view.WindowManagerGlobal")
    private val global = platform.getMethod("getInstance").invoke(null)

    private fun <T> list(name: String): T {
        @Suppress("UNCHECKED_CAST")
        return platform.getDeclaredField(name).apply { isAccessible = true }.get(global) as T
    }

    /** As the native lookup makes it (GuestNatives.threadWindows): the JVM has no hidden API rules. */
    private fun threadWindows(): ThreadWindows {
        val root = Class.forName("android.view.ViewRootImpl")
        return ThreadWindows(
            list("mLock"), list("mViews"), list("mRoots"), list("mParams"), root.getDeclaredField("mHandler"),
            root.getDeclaredMethod("setWindowStopped", Boolean::class.javaPrimitiveType), lines::add,
        )
    }

    /** The game's window in one of the platform's lists. */
    private fun entry(name: String): Any {
        val views: List<View> = list("mViews")
        val entries: List<Any> = list(name)
        return entries[views.indexOf(root)]
    }

    private fun stopped(): Boolean = entry("mRoots").let {
        it.javaClass.getDeclaredField("mStopped").apply { isAccessible = true }.getBoolean(it)
    }

    /** The token the platform's list has for the game's window. */
    private fun listed(): IBinder? = (entry("mParams") as WindowManager.LayoutParams).token

    /** Robolectric stops and restarts an activity without its windows, so this is performStop's and performRestart's part. */
    private fun platformStops(stopped: Boolean) {
        val token = (game.get().window.decorView.layoutParams as WindowManager.LayoutParams).token
        platform.getMethod("setStoppedState", IBinder::class.java, Boolean::class.java).invoke(global, token, stopped)
    }

    private fun leave() {
        windows.paused(game.get())
        game.pause()
        platformStops(true)
        game.stop()
        windows.stopped(game.get())
    }

    private fun comeBack() {
        platformStops(false)
        game.restart()
        windows.started(game.get())
        game.resume()
        windows.restored(game.get())
    }

    /** Without [ThreadWindows] this is Android 10's endless wait; the test ends it after 10 seconds. */
    @Test
    fun theMainThreadDoesNotWaitForAThreadThatWaitsForIt() {
        val own = listed()
        val watchdog = Thread {
            surface.await(10, TimeUnit.SECONDS)
            surface.countDown()
        }.apply { start() }
        Handler(thread.looper).post { surface.await() }

        leave()
        assertEquals("the main thread went on before the game's thread did", 1, surface.count)
        assertEquals("$lines", 1, lines.size)
        comeBack()
        assertEquals("and so on the way back", 1, surface.count)
        assertSame("the window is the activity's again", own, listed())

        surface.countDown()
        watchdog.join()
        onGameThread { }
        assertFalse("the window goes on with the activity", stopped())
    }

    @Test
    fun aThreadThatAnswersHasItsWindowStoppedBeforeTheMainThreadGoesOn() {
        leave()
        assertTrue(stopped())
        assertEquals(emptyList<String>(), lines.toList())
        comeBack()
        onGameThread { }
        assertFalse(stopped())
    }

    /** A game may close its window, or change it, while it is away. */
    @Test
    fun aWindowClosedMeanwhileStaysClosed() {
        leave()
        onGameThread { dialog.dismiss() }
        onGameThread { }
        comeBack()
        onGameThread { dialog.show() }
        assertSame(game.get().window.decorView.let { (it.layoutParams as WindowManager.LayoutParams).token }, listed())
        leave()
        assertTrue(stopped())
    }

    @Test
    fun aWindowOfTheMainThreadIsLeftToThePlatform() {
        val own = Dialog(game.get()).apply { setContentView(View(context)); show() }
        val other = dialog
        shadowOf(Looper.getMainLooper()).idle()
        dialog = own
        val token = listed()
        windows.paused(game.get())
        assertSame(token, listed())
        platformStops(true)
        assertTrue(stopped())
        dialog = other
    }
}
