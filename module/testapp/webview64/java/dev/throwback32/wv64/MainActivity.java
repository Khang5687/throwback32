// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.throwback32.wv64;

import android.app.Activity;
import android.content.pm.PackageInfo;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.webkit.WebView;
import android.webkit.WebViewClient;

// The module must not change 64-bit apps. This 64-bit app loads WebView (the provider is a 64/32 package,
// the case the dropped ro.dalvik.vm.isa.arm broke) and runs one line of JavaScript.
// Logs "tb32wv64: PASS ..." when the page ran the script, "tb32wv64: FAIL ..." otherwise.
public class MainActivity extends Activity {
    private static final String TAG = "tb32wv64";
    private boolean done;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            WebView web = new WebView(this);
            web.getSettings().setJavaScriptEnabled(true);
            web.setWebViewClient(new WebViewClient() {
                @Override
                public void onPageFinished(WebView view, String url) {
                    view.evaluateJavascript("6 * 7", result -> report(result));
                }
            });
            setContentView(web);
            web.loadData("<html><body><h1>tb32 webview64</h1></body></html>", "text/html", "utf-8");
        } catch (Throwable t) {
            finish("FAIL", "webview: " + t);
        }
    }

    private void report(String js) {
        PackageInfo p = WebView.getCurrentWebViewPackage();
        String provider = p == null ? "none" : p.packageName + " " + p.versionName;
        finish("42".equals(js) && Process.is64Bit() ? "PASS" : "FAIL", "js=" + js + " provider=" + provider);
    }

    private void finish(String verdict, String detail) {
        if (done) return;
        done = true;
        Log.i(TAG, verdict + " is64=" + Process.is64Bit() + " pid=" + Process.myPid() + " " + detail);
    }
}
