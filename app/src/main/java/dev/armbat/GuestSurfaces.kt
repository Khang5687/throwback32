// Throwback32 file, GPL-3.0-or-later; see LICENSE
package dev.armbat

import android.os.Handler
import android.os.Looper
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import java.util.Collections
import java.util.WeakHashMap

/**
 * Watches the SurfaceViews in a guest activity's window.
 *
 * An engine that renders from a thread of its own usually reports the window
 * to that thread from SurfaceHolder.Callback.surfaceChanged, and some drop the
 * report when the thread is not ready yet: Spider-Man Unlimited 4.9.9c ignores
 * the window until its native init finished, and its render thread then waits
 * for a window that was already handed over. On a device that init takes far
 * less time than the framework needs to create the surface; under the JIT it
 * takes longer, and the game sits on a black screen forever.
 *
 * So every surface change is logged, and when no EGL window surface was made in
 * the seconds after it, the change is reported to the guest's callbacks again,
 * with the same values. The framework itself repeats surfaceChanged whenever a
 * surface is redrawn or resized, so an engine has to take the repeat as a
 * no-op once it has the window.
 */
internal object GuestSurfaces {
    private const val TAG = "Armbat"

    // When a surface that has received no EGL window surface is reported again,
    // in milliseconds after its last change.
    private val RETRY_DELAYS = longArrayOf(1_500, 4_000, 10_000)

    // Views that draw their own content on a SurfaceView and are not an engine
    // waiting for a window: GLSurfaceView runs its own render thread from the
    // callbacks, and a repeated change restarts a VideoView's playback.
    private val NOT_ENGINES = listOf("android.opengl.GLSurfaceView", "android.widget.VideoView")

    private val main = Handler(Looper.getMainLooper())
    private val watched: MutableSet<SurfaceView> =
        Collections.newSetFromMap(WeakHashMap())
    private val roots: MutableSet<View> = Collections.newSetFromMap(WeakHashMap())

    /** Watches the SurfaceViews under [root], now and as the guest adds them. */
    fun watch(root: View) {
        scan(root)
        if (roots.add(root)) {
            root.viewTreeObserver.addOnGlobalLayoutListener { scan(root) }
        }
    }

    private fun scan(view: View) {
        if (view is SurfaceView) {
            attach(view)
        }
        if (view is ViewGroup) {
            for (index in 0 until view.childCount) {
                scan(view.getChildAt(index))
            }
        }
    }

    private fun attach(view: SurfaceView) {
        if (!watched.add(view)) {
            return
        }
        val engine = NOT_ENGINES.none { name -> isA(view.javaClass, name) }
        view.holder.addCallback(Watcher(view, engine))
        ArmbatLog.i(
            TAG,
            "surface: watching ${view.javaClass.name}" +
                (if (engine) "" else " (log only)") +
                (if (view.holder.surface?.isValid == true) ", surface already valid" else ""),
        )
    }

    private fun isA(type: Class<*>, name: String): Boolean {
        var current: Class<*>? = type
        while (current != null) {
            if (current.name == name) {
                return true
            }
            current = current.superclass
        }
        return false
    }

    private class Watcher(view: SurfaceView, private val engine: Boolean) : SurfaceHolder.Callback {
        private val view = java.lang.ref.WeakReference(view)
        private val name = view.javaClass.name

        // Bumped by every change and destroy: a check scheduled for an older
        // change has nothing to say about the surface that is there now.
        private var generation = 0

        override fun surfaceCreated(holder: SurfaceHolder) {
            ArmbatLog.i(TAG, "surface: created $name")
        }

        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
            generation++
            ArmbatLog.i(TAG, "surface: changed $name ${width}x$height format=$format")
            if (!engine) {
                return
            }
            // The window asks for the game's rate too; this names the surface that draws.
            runCatching {
                holder.surface.setFrameRate(
                    GuestFrameRate.chosen, android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                )
            }.onFailure { ArmbatLog.w(TAG, "surface: frame rate not set for $name: $it") }
            // This callback was added after the guest's own, so the guest has
            // already seen this change: a window surface it makes from now on
            // shows in the count.
            val baseline = GuestNatives.windowSurfaces()
            val current = generation
            for ((attempt, delay) in RETRY_DELAYS.withIndex()) {
                main.postDelayed({ check(holder, format, width, height, current, baseline, attempt + 1) }, delay)
            }
        }

        override fun surfaceDestroyed(holder: SurfaceHolder) {
            generation++
            ArmbatLog.i(TAG, "surface: destroyed $name")
        }

        private fun check(
            holder: SurfaceHolder,
            format: Int,
            width: Int,
            height: Int,
            changeGeneration: Int,
            baseline: Int,
            attempt: Int,
        ) {
            val target = view.get() ?: return
            if (changeGeneration != generation || !target.isAttachedToWindow) {
                return
            }
            if (holder.surface?.isValid != true) {
                return
            }
            if (GuestNatives.windowSurfaces() != baseline) {
                return
            }
            val others = callbacks(target)
            if (others == null) {
                ArmbatLog.w(TAG, "surface: no EGL window surface for $name, and its callbacks cannot be read")
                return
            }
            ArmbatLog.i(
                TAG,
                "surface: no EGL window surface for $name yet, change repeated to ${others.size} callback(s) (attempt $attempt)",
            )
            for (callback in others) {
                runCatching { callback.surfaceChanged(holder, format, width, height) }
                    .onFailure { ArmbatLog.w(TAG, "surface: repeated change failed in ${callback.javaClass.name}: $it") }
            }
        }

        /** The guest's callbacks on the view, without this one. */
        private fun callbacks(target: SurfaceView): List<SurfaceHolder.Callback>? {
            val list = runCatching {
                val field = SurfaceView::class.java.getDeclaredField("mCallbacks")
                field.isAccessible = true
                // SurfaceView guards the list with the list itself.
                val live = field.get(target) as List<*>
                synchronized(live) { live.toList() }
            }.getOrNull() ?: return null
            return list.filterIsInstance<SurfaceHolder.Callback>().filter { it !== this }
        }
    }
}
