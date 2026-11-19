// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.throwback32.nbtest;

import android.app.Activity;
import android.os.Build;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.widget.TextView;

// Phase 1 spike app: armeabi-v7a only, one JNI method. PASS when the ARMv7 code answers the expected text.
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

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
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
