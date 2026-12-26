// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.Manifest;
import android.app.AppOpsManager;
import android.app.Application;
import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;

/**
 * The game's side of old-style storage (storage_access.cpp; root's side is
 * ksu/storage.sh): whether to ask, and the one note afterwards.
 */
public final class StorageNote {
    // AppOpsManager.OPSTR_LEGACY_STORAGE
    private static final String LEGACY = "android:legacy_storage";

    private StorageNote() {
    }

    /**
     * True when old-style storage can help: the app targets Android 10 or
     * older, holds the storage permission and does not have the mode yet.
     */
    public static boolean mayAsk(Method currentApplication)
            throws IllegalAccessException, InvocationTargetException {
        Application app = (Application) currentApplication.invoke(null);
        return app != null && app.getApplicationInfo().targetSdkVersion <= 29
                && app.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                        == PackageManager.PERMISSION_GRANTED
                && !legacy(app);
    }

    /**
     * Once per game, after root had its chance: the save went through, or the
     * app has the mode now and must be opened again. Nothing when it has not.
     */
    public static void note(Method currentApplication, boolean saved)
            throws IllegalAccessException, InvocationTargetException, IOException {
        Application app = (Application) currentApplication.invoke(null);
        if (app == null || !saved && !legacy(app)) {
            return;
        }
        File marker = new File(app.getFilesDir(), "throwback32/storage-note");
        marker.getParentFile().mkdirs();
        if (!marker.createNewFile()) {
            return;
        }
        String text = saved
                ? "Throwback32: this game can save to its own folder now. If something is missing, open it again."
                : "Throwback32: close this game and open it again, so it can save.";
        new Handler(Looper.getMainLooper()).post(() -> Toast.makeText(app, text, Toast.LENGTH_LONG).show());
    }

    private static boolean legacy(Context app) {
        return app.getSystemService(AppOpsManager.class)
                .unsafeCheckOpNoThrow(LEGACY, Process.myUid(), app.getPackageName()) == AppOpsManager.MODE_ALLOWED;
    }
}
