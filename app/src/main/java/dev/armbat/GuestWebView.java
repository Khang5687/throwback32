// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.view.View;
import android.view.ViewGroup;
import android.webkit.JavascriptInterface;
import android.webkit.WebView;
import java.util.Collections;
import java.util.Set;
import java.util.WeakHashMap;

/**
 * What a guest's WebView pages had on the WebView of their era. Plain Java:
 * the app and the root module (module/src/fixes) build this one file.
 *
 * <p>Application Cache is gone from current WebView: {@code
 * window.applicationCache} is undefined, and a page written for it
 * (GreenAddress's wallet controller calls {@code
 * applicationCache.addEventListener} first thing) throws a ReferenceError that
 * stops its whole app. A cache that never has anything is a faithful stand-in
 * -- it is what the old WebView reported for a page without a manifest -- so
 * every guest WebView gets one before its next page loads.
 *
 * <p>It is a JavaScript interface object, because the platform injects those
 * into a new document before any of its scripts run. Such an object carries
 * methods only: {@code status} and the state constants read as undefined.
 */
public final class GuestWebView {
    private static final String TAG = "Armbat";

    // UI thread only, as every WebView call.
    private static final Set<WebView> prepared = Collections.newSetFromMap(new WeakHashMap<>());

    private GuestWebView() {
    }

    /** Gives every WebView under {@code root} the stand-ins, once each. */
    public static void prepare(View root) {
        if (root instanceof WebView) {
            prepareWebView((WebView) root);
        } else if (root instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) root;
            for (int index = 0; index < group.getChildCount(); index++) {
                prepare(group.getChildAt(index));
            }
        }
    }

    private static void prepareWebView(WebView webView) {
        if (!prepared.add(webView)) {
            return;
        }
        String name = webView.getClass().getName();
        try {
            webView.addJavascriptInterface(new ApplicationCache(), "applicationCache");
            ArmbatLog.INSTANCE.i(TAG, "webview: " + name + " gets an empty applicationCache");
        } catch (RuntimeException error) {
            ArmbatLog.INSTANCE.w(TAG, "webview: applicationCache for " + name + " failed: " + error);
        }
    }

    /**
     * An application cache with nothing in it. Every call is accepted and
     * nothing happens; no event is ever fired. The bridge picks a method by
     * name and argument count, so each takes the counts a page may use.
     */
    public static final class ApplicationCache {
        @JavascriptInterface public void addEventListener(String type) { }
        @JavascriptInterface public void addEventListener(String type, String listener) { }
        @JavascriptInterface public void addEventListener(String type, String listener, String options) { }
        @JavascriptInterface public void removeEventListener(String type) { }
        @JavascriptInterface public void removeEventListener(String type, String listener) { }
        @JavascriptInterface public void removeEventListener(String type, String listener, String options) { }
        @JavascriptInterface public void update() { }
        @JavascriptInterface public void abort() { }
        @JavascriptInterface public void swapCache() { }
    }
}
