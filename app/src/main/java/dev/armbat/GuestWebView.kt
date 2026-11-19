// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.view.View
import android.view.ViewGroup
import android.webkit.JavascriptInterface
import android.webkit.WebView
import java.util.Collections
import java.util.WeakHashMap

/**
 * What a guest's WebView pages had on the WebView of their era.
 *
 * Application Cache is gone from current WebView: `window.applicationCache` is
 * undefined, and a page written for it (GreenAddress's wallet controller calls
 * `applicationCache.addEventListener` first thing) throws a ReferenceError
 * that stops its whole app. A cache that never has anything is a faithful
 * stand-in -- it is what the old WebView reported for a page without a
 * manifest -- so every guest WebView gets one before its next page loads.
 *
 * It is a JavaScript interface object, because the platform injects those
 * into a new document before any of its scripts run. Such an object carries
 * methods only: `status` and the state constants read as undefined.
 */
object GuestWebView {

    private const val TAG = "Armbat"

    private val prepared: MutableSet<WebView> = Collections.newSetFromMap(WeakHashMap())

    /** Gives every WebView under [root] the stand-ins, once each. */
    fun prepare(root: View) {
        when (root) {
            is WebView -> prepareWebView(root)
            is ViewGroup -> for (index in 0 until root.childCount) {
                prepare(root.getChildAt(index))
            }
        }
    }

    private fun prepareWebView(webView: WebView) {
        if (!prepared.add(webView)) {
            return
        }
        runCatching {
            webView.addJavascriptInterface(ApplicationCache(), "applicationCache")
        }.onSuccess {
            ArmbatLog.i(TAG, "webview: ${webView.javaClass.name} gets an empty applicationCache")
        }.onFailure {
            ArmbatLog.w(TAG, "webview: applicationCache for ${webView.javaClass.name} failed: $it")
        }
    }

    /**
     * An application cache with nothing in it. Every call is accepted and
     * nothing happens; no event is ever fired. The bridge picks a method by
     * name and argument count, so each takes the counts a page may use.
     */
    @Suppress("UNUSED_PARAMETER")
    class ApplicationCache {
        @JavascriptInterface fun addEventListener(type: String?) = Unit
        @JavascriptInterface fun addEventListener(type: String?, listener: String?) = Unit
        @JavascriptInterface fun addEventListener(type: String?, listener: String?, options: String?) = Unit
        @JavascriptInterface fun removeEventListener(type: String?) = Unit
        @JavascriptInterface fun removeEventListener(type: String?, listener: String?) = Unit
        @JavascriptInterface fun removeEventListener(type: String?, listener: String?, options: String?) = Unit
        @JavascriptInterface fun update() = Unit
        @JavascriptInterface fun abort() = Unit
        @JavascriptInterface fun swapCache() = Unit
    }
}
