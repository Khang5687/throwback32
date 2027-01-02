// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import java.time.Duration
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.LooperMode

/** A game that closed: our screen first, then its last callbacks one by one, and what it saves is saved. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
@LooperMode(LooperMode.Mode.PAUSED)
class LastStepsTest {
    private val log = ArrayList<String>()
    private val main = Handler(Looper.getMainLooper())
    private val steps = LastSteps { step, after -> main.postDelayed(step, after) }

    private fun calls(vararg names: String): List<() -> Unit> = names.map { { log.add(it); Unit } }

    /** One message of the main thread. */
    private fun message() = shadowOf(Looper.getMainLooper()).runOneTask()

    @Test
    fun theSaveIsWrittenBeforeTheEndAndATouchIsAnsweredInBetween() {
        steps.begin(ClosingScreen.DRAWN_MS, calls("pause", "stop", "destroy", "process ends"))
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(ClosingScreen.DRAWN_MS - 1))
        assertEquals("the screen over the game is drawn first", emptyList<String>(), log)

        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(1).also { main.postAtTime({ log += "touch" }, due()) })
        assertEquals(listOf("pause", "touch", "stop", "destroy", "process ends"), log)
    }

    private fun due() = SystemClock.uptimeMillis() + 1

    @Test
    fun anEndThatComesFirstSkipsNothingAndRepeatsNothing() {
        steps.begin(0, calls("pause", "stop", "destroy"))
        message()
        // Swiped away, closed from the notification, or the archive's next screen opens.
        steps.finish()
        assertEquals(listOf("pause", "stop", "destroy"), log)
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(3, log.size)
    }

    /** The game opens its next screen from its onPause: the rest of this one's comes before it. */
    @Test
    fun aScreenOpenedFromAStepComesAfterTheRest() {
        steps.begin(0, listOf({ log += "pause"; steps.finish(); log += "next" }) + calls("stop", "destroy"))
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(listOf("pause", "stop", "destroy", "next"), log)
    }

    @Test
    fun aClosedGameGetsNoTouchAndKeepsItsViews() {
        val host = Robolectric.buildActivity(Activity::class.java).setup().get()
        var touched = 0
        val game = View(host).apply {
            isFocusableInTouchMode = true
            setOnTouchListener { _, _ -> touched++; true }
        }
        host.setContentView(game)
        game.requestFocus()
        fun tap() {
            val now = SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
                host.dispatchTouchEvent(MotionEvent.obtain(now, now, action, 5f, 5f, 0))
            }
        }
        shadowOf(Looper.getMainLooper()).idle()
        tap()
        assertEquals(2, touched)

        val screen = ClosingScreen.show(host)
        shadowOf(Looper.getMainLooper()).idle()
        tap()
        assertEquals("the finished game still got the tap", 2, touched)
        assertTrue("the keys stay with the game", screen.isFocused && !game.isFocused)
        assertTrue(game.isAttachedToWindow)
        assertEquals(host.findViewById<ViewGroup>(android.R.id.content), screen.parent)
    }
}
