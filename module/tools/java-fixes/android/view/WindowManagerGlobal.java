// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.view;

import java.util.ArrayList;

/** What of it Android 16 has and the lookup of the platform's windows (platform_windows.cpp) needs. */
public final class WindowManagerGlobal {
    private static final WindowManagerGlobal INSTANCE = new WindowManagerGlobal();

    private final Object mLock = new Object();
    private final ArrayList<Object> mViews = new ArrayList<>();
    private final ArrayList<ViewRootImpl> mRoots = new ArrayList<>();
    private final ArrayList<Object> mParams = new ArrayList<>();

    public static WindowManagerGlobal getInstance() {
        return INSTANCE;
    }
}
