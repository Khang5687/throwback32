// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.os.Looper
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * A game with no text field asks for the soft keyboard with its window's decor. Android opens it only for the view with
 * the focus, or for one that this view speaks for (View.checkInputConnectionProxy), so Assassin's Creed Pirates got
 * none. What the player types there comes as keys, and those reached no native game at all.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class GuestKeysTest {
    class Game : Activity() {
        val keys = mutableListOf<Int>()
        val sticks = mutableListOf<Float>()

        override fun onGenericMotionEvent(event: MotionEvent): Boolean = sticks.add(event.x)

        override fun onKeyDown(code: Int, event: KeyEvent): Boolean {
            keys += code
            return true
        }
    }

    private val host = Robolectric.buildActivity(Activity::class.java).setup().get()
    private val game = Robolectric.buildActivity(Game::class.java).create().get()
    private val decor = game.window.decorView
    private val frame = GuestLauncher.GuestFrame(host, 640, 360, game)

    private fun show(content: View = View(game)) {
        game.setContentView(content)
        frame.addView(decor, FrameLayout.LayoutParams(640, 360))
        host.setContentView(frame)
        shadowOf(Looper.getMainLooper()).idle()
    }

    /** Android's rule for the view a keyboard request names (InputMethodManager.hasServedByInputMethodLocked). */
    private fun served(view: View): Boolean {
        val focused = host.window.decorView.findFocus()
        return focused === view || focused?.checkInputConnectionProxy(view) == true
    }

    private fun down(code: Int) = KeyEvent(KeyEvent.ACTION_DOWN, code)

    /** What the keyboard is told when the field gets the focus: it asks for the options then, not before. */
    private class Field(activity: Activity) : EditText(activity) {
        var told = 0

        override fun onFocusChanged(focused: Boolean, direction: Int, previous: android.graphics.Rect?) {
            super.onFocusChanged(focused, direction, previous)
            if (focused) {
                told = EditorInfo().also(::onCreateInputConnection).imeOptions
            }
        }
    }

    private val inline = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN

    /** Minecraft PE types into a hidden field, and in landscape the keyboard's own page covered the game, blank. */
    @Test
    fun theKeyboardStaysBelowTheGame() {
        val field = Field(game).apply { imeOptions = EditorInfo.IME_ACTION_SEND }
        val button = Button(game).apply { isFocusableInTouchMode = true }
        show(LinearLayout(game).apply { addView(button); addView(field) })
        button.requestFocus()
        assertEquals("a button is no text field", 0, button.imeOptions)
        field.requestFocus()
        assertEquals(inline, field.told and inline)
        assertEquals("the field's own key stays", EditorInfo.IME_ACTION_SEND, field.told and EditorInfo.IME_MASK_ACTION)
    }

    @Test
    fun theKeyboardStaysBelowAGameThatTookTheFocusInOnCreate() {
        val field = EditText(game)
        game.setContentView(field)
        field.requestFocus()
        frame.addView(decor, FrameLayout.LayoutParams(640, 360))
        assertEquals(inline, field.imeOptions and inline)
    }

    @Test
    fun theDecorOpensTheKeyboard() {
        show()
        assertTrue(served(decor))
        assertEquals("the game's own window has no focused view, as on a phone", null, game.currentFocus)
        frame.cover()
        assertFalse(served(decor))
        frame.uncover()
        assertTrue("after the library", served(decor))
    }

    @Test
    fun aTextFieldKeepsTheKeyboardToItself() {
        val field = EditText(game)
        show(LinearLayout(game).apply { addView(field) })
        assertTrue(field.requestFocus())
        assertTrue(served(field))
        assertFalse(served(decor))
        frame.cover()
        frame.uncover()
        assertTrue("after the library", served(field))
        (field.parent as ViewGroup).removeView(field)
        assertTrue("after the field", served(decor))
    }

    @Test
    fun theLibraryKeepsItsFocus() {
        val search = EditText(host)
        val both = LinearLayout(host).apply { addView(search) }
        host.setContentView(both)
        search.requestFocus()
        frame.addView(decor, FrameLayout.LayoutParams(640, 360))
        both.addView(frame)
        assertTrue(search.isFocused)
    }

    @Test
    fun keysGoToTheQueueAndThenToTheActivity() {
        show()
        val queued = mutableListOf<Int>()
        assertTrue(frame.key(down(KeyEvent.KEYCODE_A)) { queued += it.keyCode; true })
        assertEquals("a key the game's queue took", emptyList<Int>(), game.keys)
        assertTrue(frame.key(down(KeyEvent.KEYCODE_BUTTON_A)) { queued += it.keyCode; false })
        assertEquals(listOf(KeyEvent.KEYCODE_A, KeyEvent.KEYCODE_BUTTON_A), queued)
        assertEquals(listOf(KeyEvent.KEYCODE_BUTTON_A), game.keys)
    }

    /** Unity's activity reads a gamepad in onGenericMotionEvent, and a native game in its queue. */
    @Test
    fun aStickGoesToTheQueueAndThenToTheActivity() {
        show()
        fun stick(x: Float) = MotionEvent.obtain(1, 1, MotionEvent.ACTION_MOVE, x, 0f, 0).apply { source = InputDevice.SOURCE_JOYSTICK }
        val queued = mutableListOf<Float>()
        assertTrue(frame.stick(stick(0.5f)) { queued += it.x; true })
        assertEquals("one the game's queue took", emptyList<Float>(), game.sticks)
        assertTrue(frame.stick(stick(-1f)) { queued += it.x; false })
        assertEquals("not scaled like a touch", listOf(0.5f, -1f), queued)
        assertEquals(listOf(-1f), game.sticks)
    }

    @Test
    fun thePhonesOwnKeysStayThePhones() {
        show()
        for (code in listOf(KeyEvent.KEYCODE_VOLUME_UP, KeyEvent.KEYCODE_VOLUME_DOWN, KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE)) {
            assertFalse(frame.key(down(code)) { true })
        }
        assertTrue(frame.key(down(KeyEvent.KEYCODE_MENU)) { true })
    }

    /** Android leads a key to the focused view itself; a second one from here would type every letter twice. */
    @Test
    fun aFocusedViewGetsAKeyOnce() {
        val button = Button(game).apply { isFocusableInTouchMode = true }
        show(button)
        button.requestFocus()
        assertFalse(frame.key(down(KeyEvent.KEYCODE_A)) { false })
        assertEquals(emptyList<Int>(), game.keys)
        host.window.decorView.dispatchKeyEvent(down(KeyEvent.KEYCODE_A))
        assertEquals(listOf(KeyEvent.KEYCODE_A), game.keys)
    }

    @Test
    fun arrowKeysFindTheGamesButtons() {
        val button = Button(game)
        show(LinearLayout(game).apply { addView(button) })
        assertSame(button, frame.focusSearch(View.FOCUS_DOWN))
    }
}
