// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.app.Activity;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.view.View;
import android.view.WindowManager;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;

/**
 * The windows a game opened on a thread of its own, while the game's activity
 * is stopped and started again.
 *
 * Up to Android 9 the main thread told every window of an activity itself that
 * the activity stops. Since Android 10 (WindowManagerGlobal.setStoppedState)
 * it asks the thread each window belongs to, and waits for the answer with no
 * limit. An older game's thread may have none to give: with the surface gone,
 * The Blockheads' (Apportable's) thread waits for the next one, and that one
 * comes only when the main thread goes on. Neither ever did, and the player
 * came back to a black screen.
 *
 * So from the activity's pause to its return those windows are not the
 * activity's in the platform's list, and each is told here: the message is the
 * same, but the main thread waits a moment for the answer at most.
 *
 * Main thread only. The app and the root module both use it.
 */
public final class ThreadWindows {
    /** A thread that answers does so within a frame or two. The game is off the screen by then. */
    private static final long PATIENCE_MS = 500;

    /** What stands in the platform's list for {@code own} meanwhile: the same, under a token no activity has. */
    private static final class Aside extends WindowManager.LayoutParams {
        final WindowManager.LayoutParams own;

        Aside(WindowManager.LayoutParams own) {
            this.own = own;
            copyFrom(own);
            token = new Binder();
        }
    }

    private static final class Held {
        final Object root;
        final Handler handler;
        final Aside aside;

        Held(Object root, Handler handler, Aside aside) {
            this.root = root;
            this.handler = handler;
            this.aside = aside;
        }
    }

    private final Object lock;
    private final List<View> views;
    private final List<?> roots;
    private final List<WindowManager.LayoutParams> params;
    private final Field handlerOf;
    private final Method setStopped;
    private final Consumer<String> log;
    private final Map<Activity, List<Held>> away = new IdentityHashMap<>();

    /**
     * WindowManagerGlobal's {@code mLock}, {@code mViews}, {@code mRoots} and
     * {@code mParams} (one entry a window in each list), ViewRootImpl's
     * {@code mHandler} and {@code setWindowStopped}. Hidden API: the module's
     * java_fixes.cpp looks them up, the app uses {@link #ofThisProcess}.
     */
    public ThreadWindows(Object lock, List<View> views, List<?> roots, List<WindowManager.LayoutParams> params,
            Field handlerOf, Method setStopped, Consumer<String> log) {
        this.lock = lock;
        this.views = views;
        this.roots = roots;
        this.params = params;
        this.handlerOf = handlerOf;
        this.setStopped = setStopped;
        this.log = log;
        handlerOf.setAccessible(true);
        setStopped.setAccessible(true);
    }

    /** For a process that may look hidden API up. */
    @SuppressWarnings("unchecked")
    public static ThreadWindows ofThisProcess(Consumer<String> log) throws ReflectiveOperationException {
        Class<?> type = Class.forName("android.view.WindowManagerGlobal");
        Class<?> root = Class.forName("android.view.ViewRootImpl");
        Object global = type.getMethod("getInstance").invoke(null);
        return new ThreadWindows(
                get(type, global, "mLock"),
                (List<View>) get(type, global, "mViews"),
                (List<?>) get(type, global, "mRoots"),
                (List<WindowManager.LayoutParams>) get(type, global, "mParams"),
                root.getDeclaredField("mHandler"),
                root.getDeclaredMethod("setWindowStopped", boolean.class),
                log);
    }

    private static Object get(Class<?> type, Object target, String name) throws ReflectiveOperationException {
        Field field = type.getDeclaredField(name);
        field.setAccessible(true);
        return field.get(target);
    }

    /** {@code activity} pauses: the platform may stop it next. */
    public void paused(Activity activity) {
        View decor = activity.getWindow().peekDecorView();
        if (decor == null || !(decor.getLayoutParams() instanceof WindowManager.LayoutParams)) {
            return;
        }
        List<Held> held = away.computeIfAbsent(activity, it -> new ArrayList<>());
        synchronized (lock) {
            collect(((WindowManager.LayoutParams) decor.getLayoutParams()).token, held);
        }
        if (held.isEmpty()) {
            away.remove(activity);
        }
    }

    // The windows setStoppedState would find: those of the token, and those of each such window in turn (popups).
    private void collect(IBinder token, List<Held> held) {
        if (token == null) {
            return;
        }
        for (int i = views.size() - 1; i >= 0; i--) {
            WindowManager.LayoutParams own = params.get(i);
            if (own.token != token) {
                continue;
            }
            Object root = roots.get(i);
            Handler handler;
            try {
                handler = (Handler) handlerOf.get(root);
            } catch (IllegalAccessException impossible) {
                throw new AssertionError(impossible);
            }
            if (handler.getLooper() != Looper.myLooper()) {
                Aside aside = new Aside(own);
                params.set(i, aside);
                held.add(new Held(root, handler, aside));
            }
            collect(views.get(i).getWindowToken(), held);
        }
    }

    /** {@code activity} is stopped: so are its windows, as soon as their threads take the message. */
    public void stopped(Activity activity) {
        List<Held> held = away.get(activity);
        if (held == null) {
            return;
        }
        CountDownLatch answers = tell(held, true);
        try {
            if (!answers.await(PATIENCE_MS, TimeUnit.MILLISECONDS)) {
                log.accept("windows: " + answers.getCount() + " of " + held.size() + " on the game's own threads"
                        + " did not answer that the game is left; Android 10 and later would wait for them");
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        }
    }

    /** {@code activity} starts again. Nothing waits for its windows: their threads may wait for its surface. */
    public void started(Activity activity) {
        List<Held> held = away.get(activity);
        if (held != null) {
            tell(held, false);
        }
    }

    /** {@code activity} is back, or gone for good: its windows are its own again. */
    public void restored(Activity activity) {
        if (away.remove(activity) == null) {
            return;
        }
        synchronized (lock) {
            for (int i = 0; i < params.size(); i++) {
                // One that the game changed or closed meanwhile is not ours any more.
                if (params.get(i) instanceof Aside && !heldElsewhere(params.get(i))) {
                    params.set(i, ((Aside) params.get(i)).own);
                }
            }
        }
    }

    private boolean heldElsewhere(WindowManager.LayoutParams aside) {
        return away.values().stream().flatMap(List::stream).anyMatch(held -> held.aside == aside);
    }

    private CountDownLatch tell(List<Held> windows, boolean stopped) {
        CountDownLatch answers = new CountDownLatch(windows.size());
        for (Held window : windows) {
            window.handler.post(() -> {
                try {
                    setStopped.invoke(window.root, stopped);
                } catch (InvocationTargetException thrown) {
                    // The platform runs the same on this thread, where nothing would catch it.
                    throw new IllegalStateException(thrown.getCause());
                } catch (IllegalAccessException impossible) {
                    throw new AssertionError(impossible);
                } finally {
                    answers.countDown();
                }
            });
        }
        return answers;
    }
}
