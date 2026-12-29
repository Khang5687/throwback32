// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.view.inspector.WindowInspector
import android.widget.FrameLayout
import android.widget.TextView
import java.util.Collections
import java.util.WeakHashMap

/**
 * The windows a game opens itself, over its activity's: dialogs, most of all.
 *
 * On a phone a full-screen dialog and the activity below it are the same size,
 * and a pixel of one lies on the same pixel of the other. Here the activity is
 * placed in the container's window by GuestLauncher.GuestFrame, with a margin
 * when the game's screen has another shape, and possibly larger or smaller. The
 * dialog's window is the platform's and covers the whole panel: a game that
 * takes its touches there (Apportable's games, The Blockheads) got every one
 * lower than the finger by the height of the margin. So what such a window
 * holds is placed as the activity is.
 *
 * A window smaller than the panel shares no pixels with the activity, and stays
 * as the game made it.
 */
internal object GuestWindows {
    private const val TAG = "Armbat"

    /** The game's screen on the panel: [width] x [height] of the game's pixels, each [scale] of the panel's. */
    data class Picture(val left: Float, val top: Float, val scale: Float, val width: Int, val height: Int)

    /** Where the game's screen is now; null while no game shows one. */
    @Volatile
    var picture: () -> Picture? = { null }

    private val followed: MutableSet<FrameLayout> =
        Collections.synchronizedSet(Collections.newSetFromMap(WeakHashMap<FrameLayout, Boolean>()))

    /** Places what the window of [root] holds, now and whenever the window is laid out. Its own thread only. */
    fun follow(root: View?) {
        // The platform's own frame around what the game put in. A bare view the
        // game hands to the window manager has none that could be moved.
        if (root !is FrameLayout || root.javaClass.classLoader != View::class.java.classLoader) {
            return
        }
        if (followed.add(root)) {
            root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> place(root) }
            keepInlineIme(root)
        }
        place(root)
    }

    /**
     * Legacy guest EditTexts rarely set NO_EXTRACT_UI / NO_FULLSCREEN, so in
     * landscape Android opens a blank Holo fullscreen extract overlay that can
     * trap the guest when closing the keyboard. Keep IME inline instead.
     */
    fun keepInlineIme(root: View) {
        val observer = root.viewTreeObserver
        if (!observer.isAlive) {
            return
        }
        observer.addOnGlobalFocusChangeListener { _, newFocus ->
            if (newFocus is TextView) {
                val flags = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN
                if ((newFocus.imeOptions and flags) != flags) {
                    newFocus.imeOptions = newFocus.imeOptions or flags
                }
            }
        }
    }

    /** [follow] for every window [ofGame] knows by its context: the ones a platform class showed. */
    fun followAll(ofGame: (Context) -> Boolean) {
        if (picture() == null) {
            return
        }
        WindowInspector.getGlobalWindowViews().filter { ofGame(it.context) }.forEach { root -> root.post { follow(root) } }
    }

    /** The game's screen moved, or has a new shape. */
    fun moved() = synchronized(followed) { followed.toList() }.forEach { root -> root.post { place(root) } }

    private fun place(root: FrameLayout) {
        val window = root.layoutParams as? WindowManager.LayoutParams ?: return
        val content = root.getChildAt(0) ?: return
        val game = picture() ?: return
        if (window.width != MATCH_PARENT || window.height != MATCH_PARENT) {
            return
        }
        val at = IntArray(2).also(root::getLocationOnScreen)
        val left = game.left - at[0]
        val top = game.top - at[1]
        val same = left == 0f && top == 0f && game.scale == 1f &&
            (root.width == 0 || root.width == game.width && root.height == game.height)
        val width = if (same) MATCH_PARENT else game.width
        val height = if (same) MATCH_PARENT else game.height
        val params = content.layoutParams as FrameLayout.LayoutParams
        if (params.width != width || params.height != height) {
            params.width = width
            params.height = height
            params.gravity = Gravity.TOP or Gravity.LEFT
            content.layoutParams = params
            ArmbatLog.i(TAG, "window: ${name(content)} placed at $left,$top, ${game.scale}x, as the game's screen")
        }
        content.pivotX = 0f
        content.pivotY = 0f
        content.scaleX = game.scale
        content.scaleY = game.scale
        content.translationX = left
        content.translationY = top
    }

    /** The first class of the game's own in the window, which says whose it is. */
    private fun name(view: View): String {
        if (view.javaClass.classLoader != View::class.java.classLoader) {
            return view.javaClass.name
        }
        val group = view as? ViewGroup ?: return view.javaClass.simpleName
        return (0 until group.childCount).map { name(group.getChildAt(it)) }.firstOrNull { '.' in it }
            ?: view.javaClass.simpleName
    }
}
