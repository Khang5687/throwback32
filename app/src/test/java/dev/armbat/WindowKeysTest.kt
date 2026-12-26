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
import android.view.WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** The player leaves a game with a window on a thread of its own, which waits for the game's surface from then on. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class WindowKeysTest {
    private val thread = HandlerThread("game-main").apply { start() }
    private val activity = Robolectric.buildActivity(Activity::class.java).setup().get()
    private val keys = WindowKeys(activity::getWindowManager)
    private lateinit var surface: CountDownLatch

    @After
    fun end() {
        if (::surface.isInitialized) {
            surface.countDown()
        }
        thread.quit()
    }

    private fun onGameThread(work: () -> Unit = {}) {
        val done = CountDownLatch(1)
        Handler(thread.looper).post { work(); done.countDown() }
        assertTrue("the game's thread answers", done.await(20, TimeUnit.SECONDS))
    }

    private fun surfaceGone() {
        surface = CountDownLatch(1)
        val gone = surface
        val waits = CountDownLatch(1)
        Handler(thread.looper).post { waits.countDown(); gone.await(20, TimeUnit.SECONDS) }
        waits.await(20, TimeUnit.SECONDS)
    }

    private fun surfaceBack() {
        surface.countDown()
        repeat(3) { onGameThread() }
    }

    private fun gameWindow(flags: Int = 0): View {
        lateinit var dialog: Dialog
        onGameThread {
            dialog = Dialog(activity).apply { setContentView(View(context)); window!!.addFlags(flags); show() }
        }
        // Runs once the window is laid out.
        onGameThread()
        return dialog.window!!.decorView
    }

    private val View.takesKeys: Boolean
        get() = (layoutParams as WindowManager.LayoutParams).flags and FLAG_NOT_FOCUSABLE == 0

    /** ViewRootImpl has flags it has not handed to the window manager yet. */
    private val View.untold: Boolean
        get() = parent.javaClass.getDeclaredField("mWindowAttributesChanged").apply { isAccessible = true }.getBoolean(parent)

    @Test
    fun androidKnowsBeforeTheSurfaceGoes() {
        val root = gameWindow()
        keys.leaving()
        assertTrue(keys.settle())
        assertFalse(root.takesKeys)
        assertFalse("still to be told", root.untold)
        surfaceGone()
        keys.back()
        surfaceBack()
        assertTrue(root.takesKeys)
        assertFalse("still to be told", root.untold)
    }

    /** What Android's input service tells the window; the thread reads it like any other message. */
    private fun View.androidSaysFocus(focus: Boolean) {
        val root = parent
        val tell = root.javaClass.methods.single { it.name == "windowFocusChanged" }
        tell.invoke(root, *arrayOf<Any>(focus, false).copyOf(tell.parameterCount))
    }

    /**
     * The app is opened with the game on the screen: the note that the keys are
     * gone comes a moment after the change. Android ends an app whose thread
     * leaves it unread, and a thread that waits for its surface does.
     */
    @Test
    fun theSurfaceStaysUntilTheThreadKnowsThatTheKeysAreGone() {
        val root = gameWindow()
        root.androidSaysFocus(true)
        onGameThread()
        assertTrue(root.hasWindowFocus())
        val late = Thread {
            while (root.takesKeys) Thread.sleep(1)
            Thread.sleep(60)
            root.androidSaysFocus(false)
        }
        keys.leaving()
        late.start()
        assertTrue(keys.settle())
        assertFalse(root.hasWindowFocus())
        late.join()

        // And again, with the note never coming.
        keys.back()
        root.androidSaysFocus(true)
        repeat(3) { onGameThread() }
        keys.leaving()
        assertFalse(keys.settle())
        keys.back()
        repeat(3) { onGameThread() }
        assertTrue(root.takesKeys)
    }

    @Test
    fun aThreadThatDoesNotAnswerHoldsNobodyAndChangesNothingLater() {
        val root = gameWindow()
        surfaceGone()
        keys.leaving()
        val start = System.nanoTime()
        assertFalse(keys.settle())
        assertFalse(keys.settle())
        assertTrue(System.nanoTime() - start < TimeUnit.SECONDS.toNanos(5))
        surfaceBack()
        assertTrue(root.takesKeys)
        keys.back()
        repeat(3) { onGameThread() }
        assertTrue(root.takesKeys)
        keys.leaving()
        assertTrue(keys.settle())
        assertFalse(root.takesKeys)
    }

    @Test
    fun aWindowOpenedOnTheWayOutGivesItsKeysUpToo() {
        keys.leaving()
        val root = gameWindow()
        assertTrue(keys.settle())
        assertFalse(root.takesKeys)
        assertFalse("still to be told", root.untold)
        keys.back()
        repeat(3) { onGameThread() }
        assertTrue(root.takesKeys)
    }

    /** Out of the library, and in again: the thread has still not come to what was asked before. */
    @Test
    fun aThreadThatStillWaitsHasNoKeysToGiveUpTheSecondTime() {
        val root = gameWindow()
        keys.leaving()
        assertTrue(keys.settle())
        surfaceGone()
        keys.back()
        keys.leaving()
        assertTrue(keys.settle())
        surfaceBack()
        assertFalse(root.takesKeys)
        keys.back()
        onGameThread()
        assertTrue(root.takesKeys)
    }

    @Test
    fun theLastOfManyQuickTurnsCounts() {
        val root = gameWindow()
        repeat(200) { turn ->
            keys.leaving()
            if (turn % 3 == 0) {
                keys.settle()
            }
            keys.back()
            Thread.sleep(0, turn % 7 * 100_000)
            keys.leaving()
            assertTrue(keys.settle())
            assertFalse(root.takesKeys)
            assertFalse("still to be told", root.untold)
            keys.back()
        }
        repeat(3) { onGameThread() }
        assertTrue(root.takesKeys)
    }

    @Test
    fun aWindowWithoutKeysStaysWithoutThem() {
        val root = gameWindow(FLAG_NOT_FOCUSABLE)
        keys.leaving()
        assertTrue(keys.settle())
        keys.back()
        repeat(3) { onGameThread() }
        assertFalse(root.takesKeys)
    }

    @Test
    fun aWindowOfTheMainThreadAndAClosedOneAreNobodysBusiness() {
        val own = Dialog(activity).apply { setContentView(View(context)); show() }.window!!.decorView
        lateinit var closed: Dialog
        onGameThread { closed = Dialog(activity).apply { setContentView(View(context)); show() } }
        keys.leaving()
        assertTrue(keys.settle())
        assertTrue(own.takesKeys)
        onGameThread { closed.dismiss() }
        keys.back()
        keys.leaving()
        assertTrue(keys.settle())
    }

    /** What the main thread does from pause to resume, with the platform's own setStoppedState. */
    @Test
    fun theMainThreadGoesOnWhenTheThreadIsLate() {
        val platform = Class.forName("android.view.WindowManagerGlobal")
        val global = platform.getMethod("getInstance").invoke(null)
        fun field(name: String) = platform.getDeclaredField(name).apply { isAccessible = true }.get(global)
        @Suppress("UNCHECKED_CAST")
        fun <T> list(name: String) = field(name) as List<T>
        val rootType = Class.forName("android.view.ViewRootImpl")
        val threadWindows = ThreadWindows(
            field("mLock")!!, list("mViews"), list<Any>("mRoots"), list("mParams"),
            rootType.getDeclaredField("mHandler"),
            rootType.getDeclaredMethod("setWindowStopped", Boolean::class.javaPrimitiveType),
        ) {}
        val token = (activity.window.decorView.layoutParams as WindowManager.LayoutParams).token
        fun platformStops(stopped: Boolean) = platform
            .getMethod("setStoppedState", IBinder::class.java, Boolean::class.java).invoke(global, token, stopped)

        val root = gameWindow()
        fun listed() = list<WindowManager.LayoutParams>("mParams")[list<View>("mViews").indexOfFirst { it === root }]
        val main = Looper.getMainLooper().thread
        val stuck = CountDownLatch(1)
        val watchdog = Thread {
            if (!stuck.await(15, TimeUnit.SECONDS)) {
                main.interrupt()
                surface.countDown()
            }
        }.apply { start() }
        for (late in listOf(true, false)) {
            if (late) {
                surfaceGone()
            }
            keys.leaving()
            assertEquals(!late, keys.settle())
            threadWindows.paused(activity)
            if (!late) {
                surfaceGone()
            }
            platformStops(true)
            threadWindows.stopped(activity)
            if (late) {
                // It wakes up while the player is away, and must leave the platform's list alone.
                surfaceBack()
                assertNotSame(root.layoutParams, listed())
                surfaceGone()
            }
            platformStops(false)
            threadWindows.started(activity)
            threadWindows.restored(activity)
            keys.back()
            assertTrue("the thread still waits", surface.count == 1L)
            assertSame(root.layoutParams, listed())
            surfaceBack()
            assertTrue(root.takesKeys)
        }
        stuck.countDown()
        watchdog.join()
    }
}
