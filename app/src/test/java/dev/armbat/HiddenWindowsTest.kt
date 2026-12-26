// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.Dialog
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.view.View
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** The library comes over a game that has a window on a thread of its own, as The Blockheads has. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class HiddenWindowsTest {
    private val thread = HandlerThread("game-main").apply { start() }
    private val activity = Robolectric.buildActivity(Activity::class.java).setup().get()
    private val windows = HiddenWindows()

    @After
    fun end() {
        thread.quit()
    }

    private fun onGameThread(work: () -> Unit = {}) {
        val done = CountDownLatch(1)
        Handler(thread.looper).post { work(); done.countDown() }
        assertTrue("the game's thread answers", done.await(20, TimeUnit.SECONDS))
        shadowOf(thread.looper).idle()
    }

    private fun gameWindow(): Dialog {
        lateinit var dialog: Dialog
        onGameThread { dialog = Dialog(activity).apply { setContentView(View(context)); show() } }
        return dialog
    }

    private val Dialog.root: View get() = window!!.decorView

    private fun hideAll() = windows.hide { it !== activity.window.decorView }

    @Test
    fun aWindowOfTheGamesOwnThreadGoesAndComesBack() {
        val root = gameWindow().root
        hideAll()
        onGameThread()
        assertEquals(View.INVISIBLE, root.visibility)
        windows.show()
        onGameThread()
        assertEquals(View.VISIBLE, root.visibility)
    }

    /** The game's thread waits for its surface, and the player goes in and out of the library meanwhile. */
    @Test
    fun aThreadThatWaitsEndsWithWhatWasAskedLast() {
        val root = gameWindow().root
        for (inLibrary in listOf(true, false)) {
            val surface = CountDownLatch(1)
            Handler(thread.looper).post { surface.await(20, TimeUnit.SECONDS) }
            hideAll()
            hideAll()
            windows.show()
            hideAll()
            if (!inLibrary) {
                windows.show()
            }
            surface.countDown()
            onGameThread()
            assertEquals("library in front: $inLibrary", if (inLibrary) View.INVISIBLE else View.VISIBLE, root.visibility)
            windows.show()
            onGameThread()
        }
    }

    /** The game is still on the screen, and its surface goes next. */
    @Test
    fun aWindowIsGoneForAndroidBeforeTheGameLosesItsSurface() {
        val root = gameWindow().root
        onGameThread()
        // Set while ViewRootImpl has yet to lay the window out, which is when Android hears of it.
        val untold = root.parent.javaClass.getDeclaredField("mTraversalScheduled").apply { isAccessible = true }
        assertTrue(windows.hideNow(20_000) { it !== activity.window.decorView })
        assertEquals(View.INVISIBLE, root.visibility)
        assertFalse(untold.getBoolean(root.parent))
        windows.show()
        onGameThread()
        assertEquals(View.VISIBLE, root.visibility)
    }

    @Test
    fun aThreadThatIsLateHoldsNobodyAndItsWindowIsBack() {
        val root = gameWindow().root
        val surface = CountDownLatch(1)
        Handler(thread.looper).post { surface.await(20, TimeUnit.SECONDS) }
        assertFalse(windows.hideNow(50) { it !== activity.window.decorView })
        windows.show()
        surface.countDown()
        onGameThread()
        assertEquals(View.VISIBLE, root.visibility)
    }

    @Test
    fun aWindowTheGameHidItselfStaysHidden() {
        val dialog = gameWindow()
        hideAll()
        onGameThread { dialog.root.visibility = View.GONE }
        windows.show()
        onGameThread()
        assertEquals(View.GONE, dialog.root.visibility)
    }

    @Test
    fun aWindowOfTheMainThreadGoesAtOnce() {
        val root = Dialog(activity).apply { setContentView(View(context)); show() }.root
        shadowOf(Looper.getMainLooper()).idle()
        hideAll()
        assertEquals(View.INVISIBLE, root.visibility)
        windows.show()
        assertEquals(View.VISIBLE, root.visibility)
    }
}
