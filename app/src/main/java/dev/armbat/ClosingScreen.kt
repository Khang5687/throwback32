// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.graphics.Color
import android.view.ContextThemeWrapper
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.FrameLayout
import android.widget.ProgressBar

/**
 * What the player sees while a game that closed gets its last callbacks: black
 * with a ring, not the game's last picture, which looks alive and answers no
 * touch. The game's own views stay in the window under it: a GLSurfaceView that
 * is taken out ends its render thread, which comes after onPause on a phone.
 */
internal object ClosingScreen {
    /** By then the screen is drawn; the ring turns without the main thread. */
    const val DRAWN_MS = 50L

    fun show(host: Activity): View {
        // The activity's own theme is the game's while one runs.
        val context = ContextThemeWrapper(host.applicationContext, R.style.Theme_Armbat)
        val screen = FrameLayout(context).apply {
            setBackgroundColor(Color.BLACK)
            // Takes the touches, and the keys from the game's focused view.
            isClickable = true
            isFocusableInTouchMode = true
            defaultFocusHighlightEnabled = false
            addView(ProgressBar(context), FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.CENTER))
        }
        host.addContentView(screen, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        screen.requestFocus()
        return screen
    }
}
