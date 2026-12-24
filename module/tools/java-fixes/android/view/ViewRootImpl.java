// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.view;

/** See WindowManagerGlobal. */
public final class ViewRootImpl {
    final class ViewRootHandler {}

    final ViewRootHandler mHandler = new ViewRootHandler();

    void setWindowStopped(boolean stopped) {}
}
