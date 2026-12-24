// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.R
import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.os.Looper
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import kotlin.math.min
import kotlin.random.Random

/**
 * A full-screen window a game opens itself lies over the game's screen pixel by
 * pixel, wherever that is on the panel: The Blockheads takes its touches in
 * such a window, and with a margin of 228 above the picture each one landed 228
 * too low. A smaller window stays as the game made it.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class GuestWindowsPropertyTest {
    /** What the game put in its window: it notes its size and the touches it is given. */
    private class Touched(context: Context) : View(context) {
        var touchX = Float.NaN
        var touchY = Float.NaN

        override fun onTouchEvent(event: MotionEvent): Boolean {
            touchX = event.x
            touchY = event.y
            return true
        }
    }

    private val activity: Activity by lazy { Robolectric.buildActivity(Activity::class.java).setup().get() }

    @After
    fun noGame() {
        GuestWindows.picture = { null }
    }

    private fun layout(root: View, width: Int, height: Int) {
        shadowOf(Looper.getMainLooper()).idle()
        // The second pass is the one a change during the first asks for.
        repeat(2) {
            root.measure(
                View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY),
            )
            root.layout(0, 0, width, height)
        }
        shadowOf(Looper.getMainLooper()).idle()
    }

    /** GuestLauncher.GuestFrame's own rule: as large as fits, in the middle. */
    private fun placed(panelWidth: Int, panelHeight: Int, width: Int, height: Int): GuestWindows.Picture {
        val scale = min(panelWidth / width.toFloat(), panelHeight / height.toFloat())
        return GuestWindows.Picture(
            (panelWidth - width * scale) / 2f, (panelHeight - height * scale) / 2f, scale, width, height,
        )
    }

    private fun touch(root: View, x: Float, y: Float) {
        val now = SystemClock.uptimeMillis()
        val event = MotionEvent.obtain(now, now, MotionEvent.ACTION_DOWN, x, y, 0)
        root.dispatchTouchEvent(event)
        event.recycle()
    }

    private fun check(panel: Pair<Int, Int>, game: Pair<Int, Int>, random: Random, byPlatform: Boolean) {
        val picture = placed(panel.first, panel.second, game.first, game.second)
        GuestWindows.picture = { picture }
        val content = Touched(activity)
        val dialog = Dialog(activity, R.style.Theme_Translucent_NoTitleBar_Fullscreen)
        dialog.setContentView(content, ViewGroup.LayoutParams(-1, -1))
        if (byPlatform) {
            // DialogFragment and Activity.showDialog call Dialog.show inside the
            // platform; the container finds the window afterwards.
            dialog.show()
            GuestWindows.followAll { true }
            shadowOf(Looper.getMainLooper()).idle()
        } else {
            GuestUi.show(dialog)
        }
        val root = dialog.window!!.decorView
        layout(root, panel.first, panel.second)

        assertEquals("the window's content is as wide as the game's screen", game.first, content.width)
        assertEquals("and as high", game.second, content.height)
        val x = random.nextInt(game.first)
        val y = random.nextInt(game.second)
        touch(root, picture.left + x * picture.scale, picture.top + y * picture.scale)
        assertEquals("x of a touch on the game's pixel $x,$y", x.toFloat(), content.touchX, 0.51f)
        assertEquals("y of a touch on the game's pixel $x,$y", y.toFloat(), content.touchY, 0.51f)
        dialog.dismiss()
    }

    @Test
    fun aPhoneWithAMarginAboveThePicture() {
        // The Blockheads, Widescreen off, on a OnePlus 13.
        check(1080 to 2376, 1080 to 1920, Random(1), byPlatform = false)
        check(1080 to 2376, 1080 to 1920, Random(2), byPlatform = true)
    }

    @Test
    fun aTouchLandsOnThePixelUnderTheFinger() = forAll(120) { random ->
        val panel = random.nextInt(600, 3000) to random.nextInt(600, 3000)
        val game = if (random.nextInt(5) == 0) panel else random.nextInt(320, 2600) to random.nextInt(320, 2600)
        check(panel, game, random, random.nextBoolean())
    }

    @Test
    fun aScreenThatMovesTakesItsWindowsAlong() {
        GuestWindows.picture = { placed(1080, 2376, 1080, 1920) }
        val content = Touched(activity)
        val dialog = Dialog(activity, R.style.Theme_Translucent_NoTitleBar_Fullscreen)
        dialog.setContentView(content, ViewGroup.LayoutParams(-1, -1))
        GuestUi.show(dialog)
        val root = dialog.window!!.decorView
        layout(root, 1080, 2376)

        // The phone was turned.
        val turned = placed(2376, 1080, 1920, 1080)
        GuestWindows.picture = { turned }
        GuestWindows.moved()
        layout(root, 2376, 1080)

        touch(root, turned.left + 100, 50f)
        assertEquals(100f, content.touchX, 0.51f)
        assertEquals(50f, content.touchY, 0.51f)
        assertEquals(1920, content.width)

        // And the game's screen now fills the panel.
        GuestWindows.picture = { placed(2376, 1080, 2376, 1080) }
        GuestWindows.moved()
        layout(root, 2376, 1080)
        touch(root, 7f, 9f)
        assertEquals(7f, content.touchX, 0.51f)
        assertEquals(9f, content.touchY, 0.51f)
        assertEquals(2376, content.width)
        dialog.dismiss()
    }

    @Test
    fun aSmallerWindowIsLeftAlone() {
        GuestWindows.picture = { placed(1080, 2376, 1080, 1920) }
        val dialog = Dialog(activity, R.style.Theme_DeviceDefault_Dialog)
        dialog.setContentView(Touched(activity), ViewGroup.LayoutParams(300, 200))
        GuestUi.show(dialog)
        val content = (dialog.window!!.decorView as ViewGroup).getChildAt(0)
        assertEquals(0f, content.translationY, 0f)
        assertEquals(1f, content.scaleY, 0f)
        assertEquals(ViewGroup.LayoutParams.MATCH_PARENT, content.layoutParams.height)
        dialog.dismiss()
    }
}
