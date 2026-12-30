// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.view.InputDevice
import android.view.MotionEvent
import android.view.MotionEvent.PointerCoords
import android.view.MotionEvent.PointerProperties
import android.view.View
import android.widget.FrameLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * A game's picture is enlarged to the panel, and a touch is made as much smaller. Only getX was: Talking Larry and
 * Talking Santa measure a finger's way with getRawX, which stayed in the panel's pixels.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class GuestTouchTest {
    private val host = Robolectric.buildActivity(Activity::class.java).setup().get()
    private val game = Robolectric.buildActivity(Activity::class.java).create().get()

    private fun frame(width: Int, height: Int) = GuestLauncher.GuestFrame(host, width, height, game).apply {
        addView(View(host), FrameLayout.LayoutParams(width, height))
        measure(View.MeasureSpec.makeMeasureSpec(1080, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(2400, View.MeasureSpec.EXACTLY))
        layout(0, 0, 1080, 2400)
    }

    /** Two fingers on the panel; the finger that moves is at ([x], [y]), the other one at the panel's middle. */
    private fun places(x: Float, y: Float) = arrayOf(
        PointerCoords().apply { this.x = x; this.y = y; pressure = 0.5f; size = 0.25f; touchMajor = 90f; touchMinor = 45f; toolMajor = 180f; toolMinor = 90f },
        PointerCoords().apply { this.x = 540f; this.y = 1200f; pressure = 1f },
    )

    private fun move(vararg way: Pair<Float, Float>): MotionEvent {
        val fingers = Array(2) { PointerProperties().apply { id = it * 3; toolType = MotionEvent.TOOL_TYPE_FINGER } }
        val event = MotionEvent.obtain(
            100, 200, MotionEvent.ACTION_MOVE, 2, fingers, places(way[0].first, way[0].second), 0, 0, 1f, 1f, 7, 0,
            InputDevice.SOURCE_TOUCHSCREEN, MotionEvent.FLAG_WINDOW_IS_OBSCURED,
        )
        way.drop(1).forEachIndexed { at, (x, y) -> event.addBatch(208L + 8 * at, places(x, y), 0) }
        return event
    }

    /** 480x800 on 1080x2400: 2.25 times as large, with a bar of 300 above and below. */
    @Test
    fun everyAnswerIsInTheGamesPixels() {
        val touch = frame(480, 800).inGame(move(225f to 525f, 450f to 750f, 675f to 1200f))
        assertEquals(2, touch.historySize)
        assertEquals(listOf(100f, 200f, 300f), listOf(touch.getHistoricalX(0, 0), touch.getHistoricalX(0, 1), touch.x))
        assertEquals(listOf(100f, 200f, 400f), listOf(touch.getHistoricalY(0, 0), touch.getHistoricalY(0, 1), touch.y))
        assertEquals("a window that fills the screen", listOf(300f, 400f), listOf(touch.rawX, touch.rawY))
        assertEquals("the other finger", listOf(240f, 400f, 240f, 400f), listOf(touch.getX(1), touch.getY(1), touch.getRawX(1), touch.getRawY(1)))
        assertEquals("the finger's size", listOf(40f, 20f, 80f, 40f), listOf(touch.touchMajor, touch.touchMinor, touch.toolMajor, touch.toolMinor))
    }

    @Test
    fun theRestOfTheTouchStays() {
        val touch = frame(480, 800).inGame(move(225f to 525f, 450f to 750f))
        assertEquals(MotionEvent.ACTION_MOVE, touch.action)
        assertEquals(listOf(0, 3), listOf(touch.getPointerId(0), touch.getPointerId(1)))
        assertEquals(MotionEvent.TOOL_TYPE_FINGER, touch.getToolType(1))
        assertEquals(listOf(100L, 200L, 208L), listOf(touch.downTime, touch.getHistoricalEventTime(0), touch.eventTime))
        assertEquals(listOf(0.5f, 0.25f), listOf(touch.pressure, touch.size))
        assertEquals(listOf(7, InputDevice.SOURCE_TOUCHSCREEN), listOf(touch.deviceId, touch.source))
        assertNotEquals(0, touch.flags and MotionEvent.FLAG_WINDOW_IS_OBSCURED)
    }

    /** Which finger went up is in the action, beside the kind. */
    @Test
    fun aFingerThatLeavesKeepsItsPlace() {
        val up = MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
        val touch = frame(1080, 2400).inGame(move(225f to 525f).apply { action = up })
        assertEquals(listOf(MotionEvent.ACTION_POINTER_UP, 1), listOf(touch.actionMasked, touch.actionIndex))
        assertEquals("a picture as large as the panel", listOf(225f, 525f, 90f), listOf(touch.x, touch.rawY, touch.touchMajor))
    }
}
