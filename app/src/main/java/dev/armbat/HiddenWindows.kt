// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Looper
import android.view.View
import android.view.inspector.WindowInspector
import java.util.Collections

/**
 * The game's dialogs and popups while the library lies over the game: out of
 * sight, and back as they were when the game is. Called on the main thread.
 *
 * A game may have opened a window on a thread of its own (The Blockheads
 * does), and only that thread may touch it: Android ends the process for a
 * touch from another. So each window is hidden and shown by its own thread.
 * One that waits for the game's surface does it late, and in order; nothing of
 * the game is drawn until then.
 */
internal class HiddenWindows {
    private val hidden = LinkedHashSet<View>()

    // Hidden as far as we are concerned; their thread has not come to it yet.
    private val asked: MutableSet<View> = Collections.synchronizedSet(HashSet())

    /** Hides every window on the screen that is [wanted] hidden, also when called again for new ones. */
    fun hide(wanted: (View) -> Boolean) {
        WindowInspector.getGlobalWindowViews().filter { it.visibility == View.VISIBLE && wanted(it) }.forEach { root ->
            hidden += root
            if (asked.add(root)) {
                onItsThread(root) {
                    asked -= root
                    root.visibility = View.INVISIBLE
                }
            }
        }
    }

    /** Shows them again. One the game closed or hid itself meanwhile stays so. */
    fun show() {
        hidden.forEach { root ->
            asked -= root
            onItsThread(root) {
                if (root.visibility == View.INVISIBLE) {
                    root.visibility = View.VISIBLE
                }
            }
        }
        hidden.clear()
    }

    /** The game has ended, and its windows with it. */
    fun forget() = hidden.clear()

    private fun onItsThread(root: View, work: () -> Unit) {
        // Without a parent it is on no screen any more, and nobody minds. One
        // that has yet to draw its first frame keeps what is posted until then.
        if (root.parent == null || root.handler?.looper == Looper.myLooper()) work() else root.post(work)
    }
}
