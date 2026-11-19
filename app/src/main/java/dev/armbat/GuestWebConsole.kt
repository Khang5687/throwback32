// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.webkit.ConsoleMessage
import android.webkit.WebChromeClient

/**
 * A guest page's console, written into the log.
 *
 * WebView prints a page's console to logcat, and a phone's per-process log
 * quota drops those lines while a guest starts, which is exactly when a page
 * that fails to boot reports why. [GuestDex] turns a WebChromeClient's super
 * call to onConsoleMessage into a call here; each one writes the message, then
 * does what the platform's base class does (the new form calls the old one and
 * answers false, the old one does nothing).
 */
object GuestWebConsole {

    private const val TAG = "Armbat"

    /** Set while the new form calls the old one, so a message is written once. */
    private val forwarding = ThreadLocal<Boolean>()

    @JvmStatic
    fun onConsoleMessage(client: WebChromeClient, message: ConsoleMessage): Boolean {
        ArmbatLog.i(
            TAG,
            "webview console ${message.messageLevel()?.name?.lowercase() ?: "log"}: " +
                "${message.sourceId()}:${message.lineNumber()} ${message.message()}",
        )
        forwarding.set(true)
        try {
            @Suppress("DEPRECATION")
            client.onConsoleMessage(message.message(), message.lineNumber(), message.sourceId())
        } finally {
            forwarding.set(false)
        }
        return false
    }

    @JvmStatic
    fun onConsoleMessage(client: WebChromeClient, message: String?, lineNumber: Int, sourceId: String?) {
        if (forwarding.get() == true) {
            return
        }
        ArmbatLog.i(TAG, "webview console: $sourceId:$lineNumber $message")
    }
}
