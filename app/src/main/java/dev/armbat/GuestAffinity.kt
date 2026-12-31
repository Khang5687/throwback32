// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity

/** Android refuses finishAffinity on a child activity (Escape From Chernobyl 1.0.0). */
object GuestAffinity {
    @JvmStatic
    fun finishAffinity(activity: Activity) {
        // A call typed as Activity still belongs to the game's override.
        if (activity.javaClass.getMethod("finishAffinity").declaringClass != Activity::class.java) {
            activity.finishAffinity()
        } else {
            finishSuper(activity)
        }
    }

    @JvmStatic
    fun finishSuper(activity: Activity) {
        GuestLauncher.finishAffinity(activity)
    }

    // Bottom first: closing the caller first would resume a screen that is about to close.
    internal inline fun <T> finishThrough(stack: List<T>, caller: (T) -> Boolean, finish: (T) -> Unit) {
        for (index in 0..stack.indexOfFirst(caller)) finish(stack[index])
    }
}
