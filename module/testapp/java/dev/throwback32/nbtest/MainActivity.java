// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.throwback32.nbtest;

import android.app.Activity;
import android.os.Build;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.widget.TextView;
import java.io.File;

// Phase 1 spike app: armeabi-v7a only, one JNI method. PASS when the ARMv7 code answers the expected text.
// Crash test (root mode crash reports): `--es crash native` makes the ARMv7 code write to address 0 (a guest
// SIGSEGV), `--es crash java` throws from onCreate (an uncaught Java exception). Once per 30 s: the platform
// starts the top activity again, with the same intent, after a process that killed itself.
public class MainActivity extends Activity {
    private static final String TAG = "tb32test";
    private static String loadError;

    static {
        try {
            System.loadLibrary("tb32hello");
        } catch (Throwable t) {
            loadError = t.toString();
        }
    }

    private static native String hello(int a, int b);

    private static native void crash();

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String crash = getIntent().getStringExtra("crash");
        File mark = new File(getFilesDir(), "crash-test");
        if (crash != null && System.currentTimeMillis() - mark.lastModified() > 30_000L) {
            try {
                mark.createNewFile();
            } catch (java.io.IOException ignored) {
            }
            mark.setLastModified(System.currentTimeMillis());
            if ("native".equals(crash) && loadError == null) {
                Log.i(TAG, "crash test: native");
                crash();
            } else if ("java".equals(crash)) {
                Log.i(TAG, "crash test: java");
                throw new IllegalStateException("tb32 crash test");
            }
        }
        String result;
        try {
            result = loadError != null ? "load failed: " + loadError : hello(40, 2);
        } catch (Throwable t) {
            result = "call failed: " + t;
        }
        String expected = "sum=42 arch=7 onload=1 ptr=4";
        boolean pass = expected.equals(result);
        String text = (pass ? "PASS" : "FAIL") + "\n\n"
                + "hello(40, 2) = " + result + "\n"
                + "expected     = " + expected + "\n\n"
                + "Build.CPU_ABI = " + Build.CPU_ABI + "\n"
                + "os.arch = " + System.getProperty("os.arch") + "\n"
                + "pid = " + Process.myPid() + "\n"
                + "is64Bit = " + Process.is64Bit();
        Log.i(TAG, text.replace('\n', ' '));
        TextView view = new TextView(this);
        view.setTextSize(20);
        // targetSdk 35 draws edge to edge: keep the first line clear of the title bar.
        view.setPadding(48, 420, 48, 48);
        view.setText(text);
        setContentView(view);
    }
}
