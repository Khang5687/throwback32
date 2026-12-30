// Throwback32 file, GPL-3.0-or-later; see LICENSE
package dev.armbat;

import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import java.lang.ref.WeakReference;
import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;
import java.util.WeakHashMap;
import java.util.function.IntSupplier;

/**
 * Watches the SurfaceViews in a guest activity's window. Plain Java: the app
 * and the root module (module/src/fixes) build this one file. Main thread only.
 *
 * <p>An engine that renders from a thread of its own usually reports the window
 * to that thread from SurfaceHolder.Callback.surfaceChanged, and some drop the
 * report when the thread is not ready yet: Spider-Man Unlimited 4.9.9c ignores
 * the window until its native init finished, and its render thread then waits
 * for a window that was already handed over. On a device that init takes far
 * less time than the framework needs to create the surface; under the JIT it
 * takes longer, and the game sits on a black screen forever.
 *
 * <p>So every surface change is logged, and when no EGL window surface was made
 * in the seconds after it, the change is reported to the guest's callbacks
 * again, with the same values. The framework itself repeats surfaceChanged
 * whenever a surface is redrawn or resized, so an engine has to take the repeat
 * as a no-op once it has the window. A game with no library draws from Java,
 * which the count does not see, so it is never told again: the render thread of
 * the Orange (橙光) visual novels makes a new window surface for every change.
 *
 * <p>A view that leaves the window without telling SurfaceView is put right too
 * ({@link Leaver}): Unity 4's.
 */
final class GuestSurfaces {
    private static final String TAG = "Armbat";

    // When a surface that has received no EGL window surface is reported again,
    // in milliseconds after its last change.
    private static final long[] RETRY_DELAYS = {1_500, 4_000, 10_000};

    // Views that draw their own content on a SurfaceView and are not an engine
    // waiting for a window: GLSurfaceView runs its own render thread from the
    // callbacks, and a repeated change restarts a VideoView's playback.
    private static final List<String> NOT_ENGINES = List.of("android.opengl.GLSurfaceView", "android.widget.VideoView");

    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final Set<SurfaceView> WATCHED = Collections.newSetFromMap(new WeakHashMap<>());
    private static final Set<View> ROOTS = Collections.newSetFromMap(new WeakHashMap<>());

    private GuestSurfaces() {
    }

    /**
     * Watches the SurfaceViews under {@code root}, now and as the guest adds
     * them. {@code windowSurfaces} counts the EGL window surfaces the guest
     * made so far, null for a game with no library; {@code rate} is the one its
     * windows ask for.
     */
    static void watch(View root, IntSupplier windowSurfaces, float rate) {
        scan(root, windowSurfaces, rate);
        if (ROOTS.add(root)) {
            root.getViewTreeObserver().addOnGlobalLayoutListener(() -> scan(root, windowSurfaces, rate));
        }
    }

    private static void scan(View view, IntSupplier windowSurfaces, float rate) {
        if (view instanceof SurfaceView) {
            attach((SurfaceView) view, windowSurfaces, rate);
        }
        if (view instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) view;
            for (int index = 0; index < group.getChildCount(); index++) {
                scan(group.getChildAt(index), windowSurfaces, rate);
            }
        }
    }

    private static void attach(SurfaceView view, IntSupplier windowSurfaces, float rate) {
        if (!WATCHED.add(view)) {
            return;
        }
        boolean engine = isEngine(view.getClass());
        view.getHolder().addCallback(new Watcher(view, engine, windowSurfaces, rate));
        view.addOnAttachStateChangeListener(new Leaver());
        Surface surface = view.getHolder().getSurface();
        ArmbatLog.INSTANCE.i(TAG, "surface: watching " + view.getClass().getName() + (engine ? "" : " (log only)")
            + (surface != null && surface.isValid() ? ", surface already valid" : ""));
    }

    private static boolean isEngine(Class<?> type) {
        for (Class<?> current = type; current != null; current = current.getSuperclass()) {
            if (NOT_ENGINES.contains(current.getName())) {
                return false;
            }
        }
        return true;
    }

    /**
     * Tells SurfaceView that its view left the window when the view kept that to itself. Unity 4's view does not pass
     * onDetachedFromWindow on, so that its render thread survives a pause. SurfaceView then still counts itself as in
     * the window, and a "first picture is drawn" that was on its way asks the parent, which is gone: Eyes 2.0 crashed
     * when an advert opened over it. Android sets the field again when the view comes back.
     *
     * <p>Only SurfaceView's own field: the rest of the call would end the render thread. Android lets a game made for
     * Android 8 or older reach the field, as every Unity 4 game is; for a newer one nothing changes.
     */
    private static final class Leaver implements View.OnAttachStateChangeListener {
        @Override
        public void onViewAttachedToWindow(View view) {
        }

        @Override
        public void onViewDetachedFromWindow(View view) {
            try {
                Field attached = SurfaceView.class.getDeclaredField("mAttachedToWindow");
                attached.setAccessible(true);
                if (attached.getBoolean(view)) {
                    attached.setBoolean(view, false);
                    ArmbatLog.INSTANCE.i(TAG, "surface: " + view.getClass().getName()
                        + " left the window without telling SurfaceView, told it");
                }
            } catch (ReflectiveOperationException | RuntimeException hidden) {
                // The game's target is newer than the field's list.
            }
        }
    }

    private static final class Watcher implements SurfaceHolder.Callback {
        private final WeakReference<SurfaceView> view;
        private final String name;
        private final boolean engine;
        private final IntSupplier windowSurfaces;
        private final float rate;

        // Bumped by every change and destroy: a check scheduled for an older
        // change has nothing to say about the surface that is there now.
        private int generation;

        Watcher(SurfaceView view, boolean engine, IntSupplier windowSurfaces, float rate) {
            this.view = new WeakReference<>(view);
            this.name = view.getClass().getName();
            this.engine = engine;
            this.windowSurfaces = windowSurfaces;
            this.rate = rate;
        }

        @Override
        public void surfaceCreated(SurfaceHolder holder) {
            ArmbatLog.INSTANCE.i(TAG, "surface: created " + name);
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
            int current = ++generation;
            ArmbatLog.INSTANCE.i(TAG, "surface: changed " + name + " " + width + "x" + height + " format=" + format);
            if (!engine) {
                return;
            }
            // The window asks for the game's rate too; this names the surface that draws.
            try {
                holder.getSurface().setFrameRate(rate, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
            } catch (RuntimeException error) {
                ArmbatLog.INSTANCE.w(TAG, "surface: frame rate not set for " + name + ": " + error);
            }
            if (windowSurfaces == null) {
                return;
            }
            // This callback was added after the guest's own, so the guest has
            // already seen this change: a window surface it makes from now on
            // shows in the count.
            int baseline = windowSurfaces.getAsInt();
            for (int index = 0; index < RETRY_DELAYS.length; index++) {
                int attempt = index + 1;
                MAIN.postDelayed(() -> check(holder, format, width, height, current, baseline, attempt),
                    RETRY_DELAYS[index]);
            }
        }

        @Override
        public void surfaceDestroyed(SurfaceHolder holder) {
            generation++;
            ArmbatLog.INSTANCE.i(TAG, "surface: destroyed " + name);
        }

        private void check(SurfaceHolder holder, int format, int width, int height, int change, int baseline,
                int attempt) {
            SurfaceView target = view.get();
            if (target == null || change != generation || !target.isAttachedToWindow()) {
                return;
            }
            Surface surface = holder.getSurface();
            if (surface == null || !surface.isValid() || windowSurfaces.getAsInt() != baseline) {
                return;
            }
            List<SurfaceHolder.Callback> others = callbacks(target);
            if (others == null) {
                ArmbatLog.INSTANCE.w(TAG,
                    "surface: no EGL window surface for " + name + ", and its callbacks cannot be read");
                return;
            }
            ArmbatLog.INSTANCE.i(TAG, "surface: no EGL window surface for " + name + " yet, change repeated to "
                + others.size() + " callback(s) (attempt " + attempt + ")");
            for (SurfaceHolder.Callback callback : others) {
                try {
                    callback.surfaceChanged(holder, format, width, height);
                } catch (RuntimeException | Error error) {
                    ArmbatLog.INSTANCE.w(TAG,
                        "surface: repeated change failed in " + callback.getClass().getName() + ": " + error);
                }
            }
        }

        /** The guest's callbacks on the view, without this one; null when the platform does not show them. */
        private List<SurfaceHolder.Callback> callbacks(SurfaceView target) {
            List<?> live;
            try {
                Field field = SurfaceView.class.getDeclaredField("mCallbacks");
                field.setAccessible(true);
                live = (List<?>) field.get(target);
            } catch (ReflectiveOperationException | RuntimeException error) {
                return null;
            }
            List<SurfaceHolder.Callback> others = new ArrayList<>();
            // SurfaceView guards the list with the list itself.
            synchronized (live) {
                for (Object callback : live) {
                    if (callback != this) {
                        others.add((SurfaceHolder.Callback) callback);
                    }
                }
            }
            return others;
        }
    }
}
