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
import android.view.Window
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.PopupWindow
import android.widget.TextView
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import kotlin.math.min
import kotlin.random.Random

/**
 * A full-screen window a game opens itself lies over the game's screen pixel by
 * pixel, wherever that is on the panel: The Blockheads takes its touches in
 * such a window, and with a margin of 228 above the picture each one landed 228
 * too low. A box is as large on the game's picture as it is on a screen of the
 * game's size.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class GuestWindowsPropertyTest {
    private companion object {
        const val INLINE = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN
    }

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

    /** Text that wraps, or a view of a size of its own, in a box; what it is told is what a screen of the game's size tells it. */
    private fun box(content: View): Dialog = Dialog(activity, R.style.Theme_DeviceDefault_Dialog).apply {
        window!!.setBackgroundDrawable(null)
        requestWindowFeature(Window.FEATURE_NO_TITLE)
        setContentView(content)
    }

    /** ViewRootImpl's way: some widths to choose from, then the size the box asked for. */
    private fun layoutBox(root: View, width: Int, height: Int) {
        val preferred = root.resources.getDimensionPixelSize(root.resources.getIdentifier("config_prefDialogWidth", "dimen", "android"))
        // Last of all: the real ViewRootImpl lays the window out for the test's own small screen when the queue runs.
        repeat(2) {
            shadowOf(Looper.getMainLooper()).idle()
            for (limit in listOf(preferred, (preferred + width) / 2, width).map { minOf(it, width) }) {
                root.measure(
                    View.MeasureSpec.makeMeasureSpec(limit, View.MeasureSpec.AT_MOST),
                    View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.AT_MOST),
                )
                if (root.measuredWidthAndState and View.MEASURED_STATE_TOO_SMALL == 0) break
            }
            val (w, h) = root.measuredWidth to root.measuredHeight
            root.measure(
                View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(h, View.MeasureSpec.EXACTLY),
            )
            root.layout(0, 0, w, h)
        }
    }

    @Test
    fun aBoxIsAsLargeAsOnAScreenLikeTheGames() = forAll(80) { random ->
        val width = random.nextInt(700, 1300)
        val height = random.nextInt(480, 720)
        val scale = random.nextInt(4, 13) / 4f
        val words = List(random.nextInt(1, 60)) { "word" }.joinToString(" ")
        val own = random.nextInt(20, width / 2) to random.nextInt(20, height / 2)
        fun content() = Touched(activity).takeIf { random.nextInt(2) == 0 } ?: TextView(activity).apply { text = words }
        val first = content()
        fun params(view: View) = if (view is Touched) ViewGroup.LayoutParams(own.first, own.second) else ViewGroup.LayoutParams(-2, -2)

        // On the game's own screen: no scaling, nothing of ours in the window.
        shadowOf(RuntimeEnvironment.getApplication().getSystemService(WindowManager::class.java).defaultDisplay).run {
            setWidth(width)
            setHeight(height)
        }
        first.layoutParams = params(first)
        val phone = box(first).also { it.setContentView(first, params(first)) }
        GuestWindows.picture = { GuestWindows.Picture(0f, 0f, 1f, width, height) }
        GuestUi.show(phone)
        layoutBox(phone.window!!.decorView, width, height)
        val size = phone.window!!.decorView.run { this.width to this.height }
        val asked = first.width to first.height

        val second = if (first is Touched) Touched(activity) else TextView(activity).apply { text = words }
        val dialog = box(second).also { it.setContentView(second, params(second)) }
        GuestWindows.picture = { GuestWindows.Picture(50f, 0f, scale, width, height) }
        if (random.nextBoolean()) {
            GuestUi.show(dialog)
        } else {
            // One the platform showed is found when it has been laid out.
            dialog.show()
            layoutBox(dialog.window!!.decorView, (width * scale).toInt() + 100, (height * scale).toInt())
            GuestWindows.followAll { true }
            shadowOf(Looper.getMainLooper()).idle()
        }
        val root = dialog.window!!.decorView
        layoutBox(root, (width * scale).toInt() + 100, (height * scale).toInt())

        val told = "$width x $height at $scale, ${first.javaClass.simpleName}"
        assertEquals("width, $told", asked.first, second.width)
        assertEquals("height, $told", asked.second, second.height)
        // The theme's frame around it is not enlarged.
        val across = root.paddingLeft + root.paddingRight
        val down = root.paddingTop + root.paddingBottom
        assertEquals("the box's width, $told", (size.first - across) * scale, root.width - across.toFloat(), 1.01f)
        assertEquals("the box's height, $told", (size.second - down) * scale, root.height - down.toFloat(), 1.01f)
        if (second is Touched) {
            val at = IntArray(2).also(second::getLocationInWindow)
            val x = random.nextInt(second.width)
            val y = random.nextInt(second.height)
            touch(root, at[0] + x * scale, at[1] + y * scale)
            assertEquals("x of a touch, $told", x.toFloat(), second.touchX, 0.51f)
            assertEquals("y of a touch, $told", y.toFloat(), second.touchY, 0.51f)
        }
        phone.dismiss()
        dialog.dismiss()
    }

    @Test
    fun aBoxThatGrowsOrGetsAWindowOfItsOwnSizeFollows() {
        GuestWindows.picture = { GuestWindows.Picture(0f, 0f, 2f, 800, 480) }
        val text = TextView(activity).apply { text = "one" }
        val dialog = box(text)
        GuestUi.show(dialog)
        val root = dialog.window!!.decorView
        layoutBox(root, 1600, 960)
        val one = root.height
        text.minHeight = text.height + 100
        layoutBox(root, 1600, 960)
        assertEquals("the box's height", one + 200, root.height)

        // The game now asks for pixels: its own, as before.
        dialog.window!!.setLayout(300, 200)
        GuestWindows.moved()
        layout(root, 300, 200)
        assertEquals(300, text.rootView.width)
        val at = IntArray(2).also(text::getLocationInWindow)
        assertTrue("${text.width}", at[0] + text.width <= 300 && text.width > 200)
        dialog.dismiss()
    }

    @Test
    fun aPopupIsLeftAlone() {
        GuestWindows.picture = { GuestWindows.Picture(0f, 0f, 2f, 800, 480) }
        val root = FrameLayout(activity)
        val content = Touched(activity)
        root.addView(content)
        root.layoutParams = WindowManager.LayoutParams(-2, -2, WindowManager.LayoutParams.TYPE_APPLICATION_PANEL, 0, 0)
        GuestWindows.follow(root)
        assertSame(content, root.getChildAt(0))
    }

    /** The game's own windows: a dialog, shown twice, and a popup, which is found when the container's window loses the focus. */
    @Test
    fun theKeyboardStaysBelowAWindowOfTheGame() {
        GuestWindows.picture = { GuestWindows.Picture(0f, 0f, 1f, 800, 480) }
        val fields = List(3) { EditText(activity) }
        val dialog = Dialog(activity)
        dialog.setContentView(LinearLayout(activity).apply { fields.forEach(::addView) })
        fields[0].requestFocus()
        for (field in fields.take(2)) {
            GuestUi.show(dialog)
            shadowOf(Looper.getMainLooper()).idle()
            field.requestFocus()
            assertEquals("field ${fields.indexOf(field)}", INLINE, field.imeOptions and INLINE)
            dialog.dismiss()
        }
        assertEquals("one without the focus", 0, fields[2].imeOptions)

        val typed = EditText(activity)
        val popup = PopupWindow(typed, 200, 100, true)
        typed.requestFocus()
        popup.showAtLocation(activity.window.decorView, 0, 0, 0)
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(0, typed.imeOptions)
        GuestWindows.followAll { true }
        assertEquals("before the popup takes the focus", INLINE, typed.imeOptions and INLINE)
        popup.dismiss()
    }

    @Test
    fun aBoxOnAPictureWithoutScalingIsLeftAlone() {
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
