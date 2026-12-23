// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.hardware.display.DisplayManager
import android.util.SparseArray
import android.view.Display
import java.lang.ref.WeakReference

/**
 * The display manager a guest sees.
 *
 * On a phone the screen an application draws on is display 0. A guest draws on
 * a virtual screen that has another id, so getDisplay(0) answered for the panel
 * while the window manager answered for the virtual screen. Unity 2018 reads
 * its system size from getDisplay(0) and its picture from the surface: Create
 * Your Frisk shaped a 4:3 picture for a 2376x1080 panel, drew it on a 1920x1080
 * surface and lost both sides.
 *
 * DisplayManager is final and keeps every display it has answered, so the
 * virtual screen is put there as display 0, and under its own id. The manager
 * is one of a context made for this; the container's own still answers for the
 * panel.
 */
internal object GuestDisplays {
    private const val TAG = "Armbat"

    /** [container]'s display manager with [screen] as display 0; null when this platform keeps its displays elsewhere. */
    fun manager(container: Context, screen: Display): DisplayManager? = runCatching {
        val manager = container.createDisplayContext(screen).getSystemService(DisplayManager::class.java)
        // Android 14 put the list in a class of its own, which holds each display weakly.
        val weak = runCatching { field(manager, "mDisplayCache") }.getOrNull()
        @Suppress("UNCHECKED_CAST")
        val displays = field(weak ?: manager, if (weak != null) "mDisplayCache" else "mDisplays") as SparseArray<Any>
        for (id in intArrayOf(Display.DEFAULT_DISPLAY, screen.displayId)) {
            displays.put(id, if (weak != null) WeakReference(screen) else screen)
        }
        check(manager.getDisplay(Display.DEFAULT_DISPLAY) === screen) { "display 0 is still the panel" }
        manager
    }.onFailure { ArmbatLog.w(TAG, "guest context keeps the container's display manager: $it") }
        .getOrNull()

    private fun field(owner: Any, name: String): Any =
        GuestReflection.getDeclaredField(owner.javaClass, name).apply { isAccessible = true }.get(owner)!!
}
