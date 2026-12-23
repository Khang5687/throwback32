// Throwback32 file, GPL-3.0-or-later; see LICENSE
package dev.armbat

import android.app.Activity
import android.app.Dialog
import android.os.Bundle
import android.os.Looper
import android.os.Process
import android.widget.Toast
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
        if (GuestPlayBox.handle(dialog)) return
        dialog.show()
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
