// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.R
import android.content.Context
import android.util.TypedValue
import android.view.Gravity
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewTreeObserver
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.view.inspector.WindowInspector
import android.widget.FrameLayout
import android.widget.TextView
import java.util.Collections
import java.util.WeakHashMap
import kotlin.math.ceil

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
 * A box in the middle of the panel (Android's own "Yes / No" ones) shares no
 * pixels with the activity, but it was made for the game's screen too: at 480
 * lines on a panel of 1080 it came out 2.25 times too small. So the box is
 * measured as on a screen like the game's and drawn as much larger as the
 * game's picture is ([Magnified]).
 *
 * A window with a size of its own in pixels, a popup, and a box the game's
 * picture needs no scaling for stay as the game made them.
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

    private val editors = ViewTreeObserver.OnGlobalFocusChangeListener { _, focused -> keepInlineIme(focused) }

    /**
     * Old games rarely set NO_EXTRACT_UI or NO_FULLSCREEN on a text field, so
     * in landscape Android's keyboard covers the game with a page of its own
     * that shows the field's text. For Minecraft PE's hidden field a player got
     * a blank page, and the game was stuck when he closed the keyboard. So the
     * keyboard stays below the game. It reads the options after the view has
     * the focus, and this is called on the way there.
     */
    fun keepInlineIme(focused: View?) {
        // A button is a TextView too.
        if (focused !is TextView || !focused.onCheckIsTextEditor()) {
            return
        }
        val flags = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN
        if (focused.imeOptions and flags != flags) {
            focused.imeOptions = focused.imeOptions or flags
        }
    }

    /** [keepInlineIme] for the text field that has the focus in the window of [root], and for the next ones. */
    private fun watchEditors(root: View) {
        // A dialog shown again has a new observer; the listener is in each once.
        root.viewTreeObserver.run {
            removeOnGlobalFocusChangeListener(editors)
            addOnGlobalFocusChangeListener(editors)
        }
        keepInlineIme(root.findFocus())
    }

    /** Places what the window of [root] holds, now and whenever the window is laid out. Its own thread only. */
    fun follow(root: View?) {
        root?.let(::watchEditors)
        // The platform's own frame around what the game put in. A bare view the
        // game hands to the window manager has none that could be moved.
        if (root !is FrameLayout || root.javaClass.classLoader != View::class.java.classLoader) {
            return
        }
        if (followed.add(root)) {
            root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> place(root) }
        }
        place(root)
    }

    /** [follow] for every window [ofGame] knows by its context: the ones a platform class showed. */
    fun followAll(ofGame: (Context) -> Boolean) {
        if (picture() == null) {
            return
        }
        WindowInspector.getGlobalWindowViews().filter { ofGame(it.context) }.forEach { root ->
            // The new window takes the focus next, and the keyboard reads its field then.
            if (root.handler?.looper?.isCurrentThread == true) {
                watchEditors(root)
            }
            root.post { follow(root) }
        }
    }

    /** The game's screen moved, or has a new shape. */
    fun moved() = synchronized(followed) { followed.toList() }.forEach { root -> root.post { place(root) } }

    private fun place(root: FrameLayout) {
        val window = root.layoutParams as? WindowManager.LayoutParams ?: return
        val game = picture() ?: return
        val full = window.width == MATCH_PARENT && window.height == MATCH_PARENT
        val box = !full && window.width < 0 && window.height < 0 &&
            window.type in WindowManager.LayoutParams.FIRST_APPLICATION_WINDOW..WindowManager.LayoutParams.LAST_APPLICATION_WINDOW
        if (box && game.scale != 1f) {
            magnify(root)
        }
        val content = root.getChildAt(0) ?: return
        (content as? Magnified)?.show(if (box) game.scale else 1f, game.width)
        if (!full) {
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

    /** Puts a [Magnified] around what the window of [root] holds. */
    private fun magnify(root: FrameLayout) {
        val content = root.getChildAt(0)
        // Taking a surface out of a window that shows it would end the thread that draws it.
        if (content == null || content is Magnified || root.isAttachedToWindow && holdsSurface(content)) {
            return
        }
        val focused = content.findFocus()
        val magnified = Magnified(root.context)
        val place = content.layoutParams
        root.removeViewAt(0)
        magnified.addView(content, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        root.addView(magnified, 0, place)
        focused?.requestFocus()
        ArmbatLog.i(TAG, "window: ${name(content)} enlarged as the game's picture")
    }

    private fun holdsSurface(view: View): Boolean = view is SurfaceView ||
        view is ViewGroup && (0 until view.childCount).any { holdsSurface(view.getChildAt(it)) }

    /**
     * What a box holds, measured in the game's pixels and drawn [factor] times
     * larger; Android leads the touches back through the same scale. The box's
     * width is found the way ViewRootImpl and DecorView do it, which know only
     * the panel's pixels here.
     */
    private class Magnified(context: Context) : FrameLayout(context) {
        private var factor = 1f
        private var screen = 0

        /** [screen] is the width of the game's screen. */
        fun show(factor: Float, screen: Int) {
            if (factor != this.factor || screen != this.screen) {
                this.factor = factor
                this.screen = screen
                requestLayout()
            }
        }

        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val content = getChildAt(0)
            if (factor == 1f || content == null) {
                return super.onMeasure(widthMeasureSpec, heightMeasureSpec)
            }
            val height = inGame(heightMeasureSpec)
            if (MeasureSpec.getMode(widthMeasureSpec) == MeasureSpec.EXACTLY) {
                content.measure(inGame(widthMeasureSpec), height)
            } else {
                val preferred = preferredWidth()
                // The theme's frame around the box is the window's own, and part of those widths.
                val frame = (parent as? View)?.run { paddingLeft + paddingRight } ?: 0
                for (width in listOf(preferred, (preferred + screen) / 2, screen)) {
                    content.measure(MeasureSpec.makeMeasureSpec((width - frame).coerceAtLeast(0), MeasureSpec.AT_MOST), height)
                    if (content.measuredWidthAndState and MEASURED_STATE_TOO_SMALL == 0) {
                        break
                    }
                }
                val least = leastWidth() - frame
                if (content.measuredWidth < least) {
                    content.measure(MeasureSpec.makeMeasureSpec(least, MeasureSpec.EXACTLY), height)
                }
            }
            // Too small a limit is said to be so, and ViewRootImpl offers more.
            setMeasuredDimension(
                resolveSizeAndState(onPanel(content.measuredWidth), widthMeasureSpec, 0),
                resolveSizeAndState(onPanel(content.measuredHeight), heightMeasureSpec, 0),
            )
        }

        override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
            val content = getChildAt(0) ?: return
            content.pivotX = 0f
            content.pivotY = 0f
            content.scaleX = factor
            content.scaleY = factor
            if (factor == 1f) {
                super.onLayout(changed, left, top, right, bottom)
            } else {
                content.layout(0, 0, content.measuredWidth, content.measuredHeight)
            }
        }

        private fun onPanel(size: Int) = ceil(size * factor).toInt()

        /** The hundredth keeps what [onPanel] made of a whole number of the game's pixels that number. */
        private fun inGame(spec: Int) =
            MeasureSpec.makeMeasureSpec((MeasureSpec.getSize(spec) / factor + 0.01f).toInt(), MeasureSpec.getMode(spec))

        /** The width a box is tried with first (ViewRootImpl.measureHierarchy). */
        private fun preferredWidth(): Int {
            val id = resources.getIdentifier("config_prefDialogWidth", "dimen", "android")
            return if (id == 0) screen else resources.getDimensionPixelSize(id).coerceIn(1, screen)
        }

        /** The width the box's theme asks for at least (DecorView.onMeasure). */
        private fun leastWidth(): Int {
            val metrics = resources.displayMetrics
            val portrait = metrics.widthPixels < metrics.heightPixels
            val value = TypedValue()
            val attribute = if (portrait) R.attr.windowMinWidthMinor else R.attr.windowMinWidthMajor
            if (!context.theme.resolveAttribute(attribute, value, true)) {
                return 0
            }
            return when (value.type) {
                TypedValue.TYPE_DIMENSION -> value.getDimension(metrics).toInt()
                TypedValue.TYPE_FRACTION -> value.getFraction(screen.toFloat(), screen.toFloat()).toInt()
                else -> 0
            }.coerceAtMost(screen)
        }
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
