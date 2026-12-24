// Throwback32 file, GPL-3.0-or-later; see LICENSE
package dev.armbat

import android.app.Activity
import android.app.Dialog
import android.os.Bundle
import android.os.Looper
import android.os.Process
import android.widget.Toast
import java.lang.reflect.InvocationTargetException
import java.util.Collections

/**
 * UI a guest shows from a thread of its own. [GuestDex] sends the guest's
 * Activity.showDialog, Dialog.show and Toast.show calls here.
 *
 * A thread that called Looper.prepare() but never Looper.loop() has a Looper
 * that never delivers a message, so a window it adds is never laid out or
 * drawn: Gameloft's installer checks its licence on such a thread and shows
 * its error dialogs from there.
 *
 * A managed dialog is built by the activity's onCreateDialog, so moving the
 * whole showDialog to the main thread builds it there, with handlers that run:
 * it draws and its buttons work. A Dialog or Toast the thread built itself
 * cannot be moved: its handlers belong to that thread, so the window would
 * draw with dead buttons. Those are only logged.
 *
 * A thread with no Looper at all is left alone: the platform throws there, and
 * so does the container.
 *
 * Google's error fragments are the other path: [GuestDex] sends their
 * show(FragmentManager, String) here, because that call is Google's, not a
 * framework Dialog.show. The availability box is cancelled with its game
 * cancel callback; a box that needs Google is shown as the game asked.
 */
@Suppress("DEPRECATION")
object GuestUi {
    private const val TAG = "Armbat"

    private val reported: MutableSet<String> = Collections.synchronizedSet(HashSet())

    @JvmStatic
    fun showDialog(activity: Activity, id: Int) {
        showDialog(activity, id, null)
    }

    @JvmStatic
    fun showDialog(activity: Activity, id: Int, args: Bundle?): Boolean {
        if (!stuck()) {
            return present(activity, id, args)
        }
        ArmbatLog.i(TAG, "ui: moved showDialog($id) from tid ${Process.myTid()} to main (${activity.javaClass.name})")
        activity.runOnUiThread { present(activity, id, args) }
        // The answer is whether onCreateDialog made a dialog, which only the
        // main thread learns now; an activity that asks for a dialog has one.
        return true
    }

    /**
     * Activity.showDialog shows nothing, with no error, when onCreateDialog
     * returns null: a modded installer that dropped its onCreateDialog looks
     * like a dialog that never draws. Say so once per activity and id.
     */
    private fun present(activity: Activity, id: Int, args: Bundle?): Boolean {
        val made = activity.showDialog(id, args)
        if (!made && reported.add("none:${activity.javaClass.name}:$id")) {
            ArmbatLog.w(
                TAG,
                "ui: showDialog($id) made no dialog: ${activity.javaClass.name}.onCreateDialog returned null",
            )
        }
        return made
    }

    @JvmStatic
    fun show(dialog: Dialog) {
        if (stuck()) {
            report("${dialog.javaClass.name}.show()")
        }
        val match = try {
            GuestPlayBox.match(dialog)
        } catch (error: Exception) {
            logDirectFailure(dialog, "match", error)
            null
        }
        if (match != null) {
            val handled = try {
                GuestPlayBox.handle(dialog, match)
            } catch (error: Exception) {
                logDirectFailure(dialog, "handle", error)
                false
            }
            if (handled) return
            if (match.kind == GuestPlayBox.Kind.NONE) {
                GuestPlayBox.directLog(dialog, match)?.let { ArmbatLog.w(TAG, it) }
            }
        }
        dialog.show()
        // Before its first layout, so the game never sees another size.
        GuestWindows.follow(dialog.window?.peekDecorView())
    }

    /** A failed match or handle must not swallow the game's dialog or its error. */
    private fun logDirectFailure(dialog: Dialog, step: String, error: Throwable) {
        val cause = (error as? InvocationTargetException)?.targetException ?: error
        ArmbatLog.w(
            TAG,
            "play box: direct dialog $step failed: ${cause.javaClass.name}: ${cause.message}; " +
                "dialog ${dialog.javaClass.name}; tid ${Process.myTid()} " +
                "${Thread.currentThread().name}; showing dialog",
        )
    }

    /**
     * Google Play services' ErrorDialogFragment and SupportErrorDialogFragment.
     * Their newInstance clears the dialog's own cancel listener and keeps the
     * game's listener in the fragment, so an availability box is closed as Back
     * would close it: dialog.cancel(), then the fragment's onCancel once. A
     * needs-Google box is shown normally. The classes are the game's.
     */
    @JvmStatic
    fun show(fragment: Any, manager: Any, tag: String?) {
        show(fragment, manager, tag, isGoogleErrorFragment(fragment))
    }

    /** The [googleErrorFragment] flag is explicit for tests; the dex route sets it. */
    internal fun show(fragment: Any, manager: Any, tag: String?, googleErrorFragment: Boolean) {
        val made = errorDialog(fragment)
        val dialog = made.getOrNull()
        if (dialog == null) {
            if (googleErrorFragment) {
                val detail = if (made.isFailure) {
                    "onCreateDialog failed: ${errorText(made.exceptionOrNull())}"
                } else {
                    "onCreateDialog returned null"
                }
                logFragment(fragment, detail)
            }
            showFragment(fragment, manager, tag, logged = googleErrorFragment)
            return
        }
        val match = GuestPlayBox.match(dialog)
        GuestPlayBox.handle(dialog, match)
        if (match.kind == GuestPlayBox.Kind.AVAILABILITY) {
            // The dialog's own listener was cleared by newInstance; the game's
            // is on the fragment, reached by its onCancel. dialog.cancel() has
            // already run in GuestPlayBox.handle, and this is the one Back
            // callback.
            onCancel(fragment, dialog)
            return
        }
        val logged = match.kind == GuestPlayBox.Kind.NEEDS_GOOGLE
        if (match.kind == GuestPlayBox.Kind.NONE && googleErrorFragment) {
            logFragment(fragment, "box not recognized: ${match.reason ?: "no reason"}")
        }
        showFragment(fragment, manager, tag, logged = logged)
    }

    private fun isGoogleErrorFragment(fragment: Any): Boolean =
        fragment.javaClass.name in GOOGLE_ERROR_FRAGMENTS

    private val GOOGLE_ERROR_FRAGMENTS = setOf(
        "com.google.android.gms.common.ErrorDialogFragment",
        "com.google.android.gms.common.SupportErrorDialogFragment",
    )

    private fun errorText(error: Throwable?): String {
        val cause = (error as? InvocationTargetException)?.targetException ?: error
        return "${cause?.javaClass?.name}: ${cause?.message}"
    }

    /** One line for a Google error fragment the matcher did not already report. */
    private fun logFragment(fragment: Any, detail: String) {
        ArmbatLog.w(
            TAG,
            "play box: ${fragment.javaClass.name} arrived; $detail; " +
                "tid ${Process.myTid()} ${Thread.currentThread().name}; showing fragment",
        )
    }

    private fun errorDialog(fragment: Any): Result<Dialog?> = runCatching {
        when (val made = fragment.javaClass.getMethod("onCreateDialog", Bundle::class.java)
            .invoke(fragment, null)) {
            null -> null
            is Dialog -> made
            else -> throw IllegalArgumentException("onCreateDialog returned ${made.javaClass.name}")
        }
    }

    private fun onCancel(fragment: Any, dialog: Dialog) {
        val method = fragment.javaClass.methods.firstOrNull {
            it.name == "onCancel" &&
                it.parameterTypes.size == 1 &&
                it.parameterTypes[0].isInstance(dialog)
        } ?: return
        try {
            method.invoke(fragment, dialog)
        } catch (error: InvocationTargetException) {
            throw error.targetException
        }
    }

    private fun showFragment(fragment: Any, manager: Any, tag: String?, logged: Boolean) {
        val method = fragment.javaClass.methods.firstOrNull {
            it.name == "show" &&
                it.parameterTypes.size == 2 &&
                it.parameterTypes[0].isInstance(manager) &&
                it.parameterTypes[1] == String::class.java
        }
        if (method == null) {
            if (!logged) {
                ArmbatLog.w(TAG, "play box: no show(FragmentManager, String) on ${fragment.javaClass.name}")
            }
            return
        }
        try {
            method.invoke(fragment, manager, tag)
        } catch (error: InvocationTargetException) {
            throw error.targetException
        }
    }

    @JvmStatic
    fun show(toast: Toast) {
        if (stuck()) {
            report("Toast.show()")
        }
        toast.show()
    }

    /** Whether this thread has a Looper that is not looping now. */
    private fun stuck(): Boolean {
        val looper = Looper.myLooper() ?: return false
        if (looper === Looper.getMainLooper()) {
            return false
        }
        // A message the Looper dispatches runs inside Looper.loop; anything
        // else on a thread with a Looper runs before or instead of the loop.
        return Thread.currentThread().stackTrace.none { frame ->
            frame.className == "android.os.Looper" && frame.methodName == "loop"
        }
    }

    private fun report(what: String) {
        val tid = Process.myTid()
        if (reported.add("$tid:$what")) {
            ArmbatLog.w(
                TAG,
                "ui: $what from tid $tid, whose Looper never loops: left there, it was built on that thread",
            )
        }
    }
}
