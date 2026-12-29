// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.app.Activity;
import android.app.Application;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.View;
import android.view.WindowManager;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.net.Proxy;
import java.net.URL;
import java.net.URLConnection;
import java.net.URLStreamHandler;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The Java side of the root module's per-game fixes. The container app
 * rewrites a guest's calls (GuestDex) and drives its activities; under the
 * module the game is an installed app with its own classes, so the same fixes
 * go in through the platform's own seams. java_fixes.cpp loads this class
 * from memory, only in the processes that need it, and calls the entry points
 * below. What a fix does is the app's own code: GuestHttp, GuestWebView,
 * FrameRates, GuestSurfaces, FpsLimit, OfflineNetwork, SlowGame, ThreadWindows.
 */
public final class ModuleFixes {
    private ModuleFixes() {
    }

    /** The process's http handler: {@code platform}, the one it replaces, and GuestHttp around what that opens. */
    public static URLStreamHandler http(URLStreamHandler platform) throws NoSuchMethodException {
        return new HttpHandler(platform);
    }

    /**
     * The phone service (ITelephony, {@code type}) as an app of the game's age
     * knew it: asked for the network type without a permission the game never
     * heard of, it answers "unknown". To an app that targets Android 11 or
     * later it throws, and the game's network receiver takes the game down.
     */
    public static Object telephony(Object phone, Class<?> type) {
        return java.lang.reflect.Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {type},
                (proxy, method, arguments) -> {
                    try {
                        return method.invoke(phone, arguments);
                    } catch (InvocationTargetException thrown) {
                        String name = method.getName();
                        if (thrown.getCause() instanceof SecurityException
                                && (name.equals("getNetworkTypeForSubscriber")
                                        || name.equals("getDataNetworkTypeForSubscriber"))) {
                            return 0; // TelephonyManager.NETWORK_TYPE_UNKNOWN
                        }
                        throw thrown.getCause();
                    }
                });
    }

    /**
     * The system's connectivity service ({@code binder}, an IBinder of
     * {@code binderType}) for a game that plays offline. Every
     * ConnectivityManager the game makes asks the binder for the interface
     * {@code type} first, and gets {@code service} with OfflineNetwork's answers.
     */
    public static Object offline(Object binder, Class<?> binderType, Object service, Class<?> type) {
        return binder(binder, binderType, OfflineNetwork.wrap(type, service, () -> true), type);
    }

    /** The same for a game that is online: OfflineNetwork.unblocked. */
    public static Object unblocked(Object binder, Class<?> binderType, Object service, Class<?> type) {
        return binder(binder, binderType, OfflineNetwork.unblocked(type, service), type);
    }

    private static Object binder(Object binder, Class<?> binderType, Object local, Class<?> type) {
        return java.lang.reflect.Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {binderType},
                (proxy, method, arguments) -> {
                    if (method.getName().equals("queryLocalInterface")) {
                        return local;
                    }
                    try {
                        return method.invoke(binder, arguments);
                    } catch (InvocationTargetException thrown) {
                        throw thrown.getCause();
                    }
                });
    }

    /** The 60 fps switch's {@code fps} into the game's file in {@code filesDir}, its external files (FpsLimit). */
    public static void fpsLimit(String filesDir, int fps) {
        String done = FpsLimit.set(new File(filesDir, FpsLimit.FILE), fps);
        if (done != null) {
            ArmbatLog.INSTANCE.i("Armbat", "fps: " + done);
        }
    }

    /** GuestWebView for every activity. {@code currentApplication} is ActivityThread's. */
    public static void webView(Method currentApplication) {
        watch(currentApplication, new WebViews());
    }

    /**
     * Every activity's window asks for {@code rate}, or for the default when
     * the panel no longer has it, and its surfaces are watched (GuestSurfaces).
     * With {@code sixtyFps} on, so is its speed (SlowGame).
     */
    public static void gameWindows(Method currentApplication, float rate, boolean sixtyFps) {
        watch(currentApplication, new GameWindows(rate, sixtyFps));
    }

    /** ThreadWindows for the activities of {@link #gameWindows}, which follows; the arguments are its constructor's. */
    public static void threadWindows(Object lock, List<View> views, List<?> roots,
            List<WindowManager.LayoutParams> params, Field handlerOf, Method setStopped) {
        threadWindows = new ThreadWindows(lock, views, roots, params, handlerOf, setStopped, line ->
                ArmbatLog.INSTANCE.i("Armbat", line));
    }

    /** Null when the platform's list of windows could not be found. */
    private static ThreadWindows threadWindows;

    /** How many EGL window surfaces the guest made so far (java_fixes.cpp registers it). */
    static native int windowSurfaces();

    /** How many frames the guest showed so far; registered only for a game with 60 fps on. */
    static native int framesShown();

    /**
     * Leaves the mark for the Throwback32 app, which reads it as root when the
     * player opens it, and puts 30 fps back if our list had picked 60. Not in
     * the run that downloads {@code options}: that one draws 30.
     */
    private static void tooSlow(File files, File options) {
        if (!FpsLimit.has(options, FpsLimit.HIGH)) {
            return;
        }
        File mark = new File(files, SlowGame.MARK);
        mark.getParentFile().mkdirs();
        try {
            mark.createNewFile();
            ArmbatLog.INSTANCE.i("Armbat", "fps: this phone is too slow for 60 fps");
        } catch (IOException error) {
            ArmbatLog.INSTANCE.w("Armbat", "fps: too slow for 60 fps, and no mark could be left: " + error);
        }
    }

    /**
     * Before the Application exists, it is asked for again from the front of
     * the main thread's queue: that is after the bind that runs now and before
     * the first activity's launch. This class may not look the method up itself
     * (hidden API), so java_fixes.cpp hands it over.
     */
    private static void watch(Method currentApplication, Application.ActivityLifecycleCallbacks watcher) {
        if (!register(currentApplication, watcher)) {
            new Handler(Looper.getMainLooper()).postAtFrontOfQueue(() -> {
                if (!register(currentApplication, watcher)) {
                    // The game runs on without the fix, as it did before it.
                    ArmbatLog.INSTANCE.w("Armbat", "module fixes: no application to watch");
                }
            });
        }
    }

    private static boolean register(Method currentApplication, Application.ActivityLifecycleCallbacks watcher) {
        try {
            Application application = (Application) currentApplication.invoke(null);
            if (application == null) {
                return false;
            }
            application.registerActivityLifecycleCallbacks(watcher);
            return true;
        } catch (ReflectiveOperationException error) {
            throw new IllegalStateException(error);
        }
    }

    private static final class HttpHandler extends URLStreamHandler {
        private final URLStreamHandler platform;
        // Protected in URLStreamHandler, so another handler's can only be
        // called this way. Part of the public API: no hidden API rule applies.
        private final Method open;
        private final Method openWithProxy;

        HttpHandler(URLStreamHandler platform) throws NoSuchMethodException {
            this.platform = platform;
            open = URLStreamHandler.class.getDeclaredMethod("openConnection", URL.class);
            openWithProxy = URLStreamHandler.class.getDeclaredMethod("openConnection", URL.class, Proxy.class);
            open.setAccessible(true);
            openWithProxy.setAccessible(true);
        }

        @Override
        protected URLConnection openConnection(URL url) throws IOException {
            return GuestHttp.following(platform(open, url), null);
        }

        @Override
        protected URLConnection openConnection(URL url, Proxy proxy) throws IOException {
            return GuestHttp.following(platform(openWithProxy, url, proxy), proxy);
        }

        @Override
        protected int getDefaultPort() {
            return 80;
        }

        private URLConnection platform(Method method, Object... arguments) throws IOException {
            try {
                return (URLConnection) method.invoke(platform, arguments);
            } catch (InvocationTargetException thrown) {
                Throwable cause = thrown.getCause();
                if (cause instanceof IOException) {
                    throw (IOException) cause;
                }
                if (cause instanceof RuntimeException) {
                    throw (RuntimeException) cause;
                }
                throw (Error) cause;
            } catch (IllegalAccessException impossible) {
                throw new AssertionError(impossible);
            }
        }
    }

    private static final class GameWindows extends Watcher {
        private final float stored;
        private final Map<Activity, RateRetry> retries = new HashMap<>();
        private final boolean sixtyFps;
        private SlowGame speed;

        GameWindows(float stored, boolean sixtyFps) {
            this.stored = stored;
            this.sixtyFps = sixtyFps;
        }

        // Before the game's onCreate, so its first surface is made at this rate.
        @Override
        public void onActivityPreCreated(Activity activity, Bundle state) {
            // Video ads need it (host_java.cpp, which serves the activity whose
            // onCreate loads the first library; the others get it here).
            activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED);
            ask(activity, "created");
        }

        @Override
        public void onActivityStarted(Activity activity) {
            if (threadWindows != null) {
                threadWindows.started(activity);
            }
        }

        @Override
        public void onActivityResumed(Activity activity) {
            if (threadWindows != null) {
                threadWindows.restored(activity);
            }
            float rate = ask(activity, "resumed");
            retries.computeIfAbsent(activity, it -> new RateRetry(it, line ->
                    ArmbatLog.INSTANCE.i("Armbat", "display: " + line))).asked(rate);
            // The window reaches the screen after this, so the first surface is seen too.
            GuestSurfaces.watch(activity.getWindow().getDecorView(), ModuleFixes::windowSurfaces, rate);
            if (sixtyFps) {
                if (speed == null) {
                    File files = activity.getFilesDir();
                    File options = new File(activity.getExternalFilesDir(null), FpsLimit.FILE);
                    speed = new SlowGame(activity.getApplicationContext(), ModuleFixes::framesShown,
                            () -> tooSlow(files, options));
                }
                speed.resumed();
            }
        }

        @Override
        public void onActivityPaused(Activity activity) {
            RateRetry retry = retries.get(activity);
            if (retry != null) {
                retry.stop();
            }
            if (speed != null) {
                speed.paused();
            }
            if (threadWindows != null) {
                threadWindows.paused(activity);
            }
        }

        @Override
        public void onActivityStopped(Activity activity) {
            if (threadWindows != null) {
                threadWindows.stopped(activity);
            }
        }

        @Override
        public void onActivityDestroyed(Activity activity) {
            retries.remove(activity);
            if (threadWindows != null) {
                threadWindows.restored(activity);
            }
        }

        private float ask(Activity activity, String why) {
            Display display = activity.getDisplay();
            float rate = display == null ? FrameRates.RATE : FrameRates.usable(stored, FrameRates.choices(display));
            String asked = FrameRates.ask(activity.getWindow(), display, rate);
            if (asked != null) {
                ArmbatLog.INSTANCE.i("Armbat", "display: " + activity.getClass().getName() + " " + why + " " + asked);
            }
            return rate;
        }
    }

    private static final class WebViews extends Watcher {
        // The two places the container app does it: after onCreate, and when
        // the activity is shown with a WebView it made later.
        @Override
        public void onActivityPostCreated(Activity activity, Bundle state) {
            // One that finished in onCreate gets no decor from the platform,
            // and asking for one builds it.
            if (!activity.isFinishing()) {
                GuestWebView.prepare(activity.getWindow().getDecorView());
            }
        }

        @Override
        public void onActivityResumed(Activity activity) {
            GuestWebView.prepare(activity.getWindow().getDecorView());
        }

    }

    private abstract static class Watcher implements Application.ActivityLifecycleCallbacks {
        @Override public void onActivityCreated(Activity activity, Bundle state) { }
        @Override public void onActivityStarted(Activity activity) { }
        @Override public void onActivityPaused(Activity activity) { }
        @Override public void onActivityStopped(Activity activity) { }
        @Override public void onActivitySaveInstanceState(Activity activity, Bundle state) { }
        @Override public void onActivityDestroyed(Activity activity) { }
    }
}
