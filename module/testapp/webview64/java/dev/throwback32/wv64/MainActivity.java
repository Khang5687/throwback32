// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.throwback32.wv64;

import android.app.Activity;
import android.content.pm.PackageInfo;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import java.io.BufferedReader;
import java.io.FileReader;
import java.io.IOException;

// The module must not change 64-bit apps. This 64-bit app loads WebView (the provider is a 64/32 package,
// the case the dropped ro.dalvik.vm.isa.arm broke) and runs one line of JavaScript.
// Logs "tb32wv64: PASS ..." when the page ran the script, "tb32wv64: FAIL ..." otherwise.
// It also logs which of the module's mounts it sees: "tb32wv64: mounts seen=<n> ...", 0 when they are hidden.
public class MainActivity extends Activity {
    private static final String TAG = "tb32wv64";
    private boolean done;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        logMounts();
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

    // The module's three mount points, with a root tool's name as the source.
    private void logMounts() {
        int seen = 0;
        StringBuilder points = new StringBuilder();
        try (BufferedReader mounts = new BufferedReader(new FileReader("/proc/self/mountinfo"))) {
            for (String line = mounts.readLine(); line != null; line = mounts.readLine()) {
                if (line.matches("(\\S+ ){4}(/mnt/tb32|/system/bin|/system/lib64) .* - \\S+ (KSU|APatch|magisk) .*")) {
                    seen++;
                    points.append(' ').append(line.split(" ")[4]);
                }
            }
            Log.i(TAG, "mounts seen=" + seen + points);
        } catch (IOException e) {
            Log.i(TAG, "mounts unread: " + e);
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
