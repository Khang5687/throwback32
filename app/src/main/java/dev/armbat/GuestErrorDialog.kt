// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.Dialog
import android.content.DialogInterface
import android.content.res.Resources
import java.lang.reflect.InvocationTargetException

/**
 * Google's box for a phone without the Play Store, in a game whose copy of the
 * library lacks a text of it (Angry Birds Go 2.9.1: its gms `R$string` has two
 * fields). Building it throws in the game's own code. [GuestDex] sends
 * GoogleApiAvailability.getErrorDialog here; a box that can be built is the
 * library's own, one that cannot is answered like the boxes [GuestPlayBox]
 * closes: cancelled when the game shows it.
 */
object GuestErrorDialog {
    /** [availability] is a class of the game's dex, so its type is not known here. */
    @JvmStatic
    fun getErrorDialog(availability: Any, activity: Activity, code: Int, request: Int): Dialog? =
        getErrorDialog(availability, activity, code, request, null)

    @JvmStatic
    fun getErrorDialog(
        availability: Any,
        activity: Activity,
        code: Int,
        request: Int,
        cancelled: DialogInterface.OnCancelListener?,
    ): Dialog? {
        // The three-argument method of the library only calls this one.
        val build = availability.javaClass.getMethod(
            "getErrorDialog",
            Activity::class.java,
            Int::class.java,
            Int::class.java,
            DialogInterface.OnCancelListener::class.java,
        )
        try {
            return build.invoke(availability, activity, code, request, cancelled) as Dialog?
        } catch (wrapped: InvocationTargetException) {
            val error = wrapped.targetException
            if (error !is NoSuchFieldError && error !is Resources.NotFoundException) {
                throw error
            }
            ArmbatLog.w("Armbat", "play box: the game's own box for code $code cannot be built: $error")
        }
        return Unbuilt(activity).apply { setOnCancelListener(cancelled) }
    }

    private class Unbuilt(activity: Activity) : Dialog(activity) {
        override fun show() = cancel()
    }
}
