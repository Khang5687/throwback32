package android.app;

import android.os.Bundle;
import android.util.Log;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewGroup.LayoutParams;
import java.lang.reflect.Field;

/**
 * The container's android.app.NativeActivity.
 *
 * The platform class cannot host an armeabi-v7a archive: it looks for a 64-bit
 * library, dlopens it and hands the framework's native glue an activity whose
 * code would have to run as arm64 in this process. This class keeps the same
 * contract towards the archive (onCreate starts the native world, the window
 * arrives later, the lifecycle is forwarded) but the code behind it runs in the
 * guest world under the JIT.
 *
 * It has to carry this name: the runtime verifies that the loader resolves
 * android.app.NativeActivity to the class it is defining, and refuses anything
 * else. The container's guest class loader answers the name with this dex.
 */
public class NativeActivity extends Activity implements SurfaceHolder.Callback2 {
    private static final String TAG = "Armbat";
    /** The platform class's own key, for a state that crosses between them. */
    private static final String KEY_NATIVE_SAVED_STATE = "android:native_state";

    /**
     * The surface of the archive's window.
     *
     * In the platform it belongs to the window and to nothing in it: the
     * archive may change the content as often as it likes. Minecraft PE does
     * each time it opens the keyboard, and lost its picture for good while this
     * view was the content. So it lies beside the content, and over it: the
     * platform draws no view of a window whose surface was taken.
     */
    private final class WindowSurface extends SurfaceView {
        private final View firstContent;

        WindowSurface(View firstContent) {
            super(NativeActivity.this);
            this.firstContent = firstContent;
        }

        /** The window comes up. The platform asks only now who takes its surface. */
        @Override
        protected void onAttachedToWindow() {
            SurfaceHolder.Callback2 taker = taker();
            if (taker == null) {
                // The archive draws on views of its own (Unity's takeSurface(null)).
                setVisibility(GONE);
            } else {
                getHolder().addCallback(taker);
            }
            super.onAttachedToWindow();
        }

        private SurfaceHolder.Callback2 taker() {
            try {
                Field taker = (Field) Class.forName("dev.armbat.GuestReflection")
                        .getMethod("getDeclaredField", Class.class, String.class)
                        .invoke(null, getWindow().getClass(), "mTakeSurfaceCallback");
                taker.setAccessible(true);
                return (SurfaceHolder.Callback2) taker.get(getWindow());
            } catch (ReflectiveOperationException error) {
                Log.w(TAG, "who takes the window's surface is not known", error);
                // One with views of its own has them in place by now.
                return firstContent.getParent() != null ? NativeActivity.this : null;
            }
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        getWindow().takeSurface(this);
        View content = new View(this);
        setContentView(content);
        ((ViewGroup) getWindow().getDecorView()).addView(new WindowSurface(content),
                new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));

        // The native side starts before the window exists, exactly as in the
        // platform class: the engine sets itself up here and waits for the
        // surface before it draws anything. The activity object goes first:
        // ANativeActivity.clazz is part of the struct onCreate receives.
        call("activity", Object.class, this);
        call("create", byte[].class, savedInstanceState == null
                ? null : savedInstanceState.getByteArray(KEY_NATIVE_SAVED_STATE));
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        call("windowCreated", Surface.class, holder.getSurface());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
    }

    @Override
    public void surfaceRedrawNeeded(SurfaceHolder holder) {
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        call("windowDestroyed", null, null);
    }

    @Override
    protected void onSaveInstanceState(Bundle outState) {
        super.onSaveInstanceState(outState);
        try {
            Object instance = natives();
            byte[] state = (byte[]) instance.getClass().getMethod("saveState").invoke(instance);
            if (state != null) {
                outState.putByteArray(KEY_NATIVE_SAVED_STATE, state);
            }
        } catch (Throwable error) {
            Log.e(TAG, "guest saveState failed", error);
        }
    }

    @Override
    protected void onStart() {
        super.onStart();
        send(0);
    }

    @Override
    protected void onResume() {
        super.onResume();
        send(1);
    }

    @Override
    protected void onPause() {
        send(3);
        super.onPause();
    }

    @Override
    protected void onStop() {
        send(4);
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        send(5);
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        send(6);
    }

    /**
     * Reaches the container without a compile-time dependency: this dex is
     * built on its own and only meets dev.armbat.GuestNatives at runtime.
     */
    private static Object nativeInstance;

    private static Object natives() throws Exception {
        Object instance = nativeInstance;
        if (instance == null) {
            Class<?> type = Class.forName("dev.armbat.GuestNatives");
            instance = type.getField("INSTANCE").get(null);
            nativeInstance = instance;
        }
        return instance;
    }

    private static void send(int event) {
        try {
            Object instance = natives();
            instance.getClass().getMethod("lifecycle", int.class).invoke(instance, event);
        } catch (Throwable error) {
            Log.e(TAG, "guest lifecycle " + event + " failed", error);
        }
    }

    private static void call(String name, Class<?> type, Object argument) {
        try {
            Object instance = natives();
            if (type == null) {
                instance.getClass().getMethod(name).invoke(instance);
            } else {
                instance.getClass().getMethod(name, type).invoke(instance, argument);
            }
        } catch (Throwable error) {
            Log.e(TAG, "guest " + name + " failed", error);
        }
    }
}
