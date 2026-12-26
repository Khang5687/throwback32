// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.os.Build
import android.view.Display
import android.view.WindowManager.LayoutParams
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Proxy

/**
 * The windows a game hangs on another window: a popup, a menu, a spinner's
 * list, the hidden text field Minecraft PE types into.
 *
 * The game's window manager names the virtual screen, and the container's
 * window is on the panel. A dialog carries the container activity's token, and
 * Android finds the panel by it. A popup carries its parent window instead, and
 * up to Android 15 the activity was then searched on the screen the game named:
 * not found, and showAtLocation threw BadTokenException ("is your activity
 * running?"). Android 15 QPR1 takes the parent's screen
 * (WindowManagerService.addWindow), and so do we on the versions before it.
 */
internal object GuestPopups {
    private const val TAG = "Armbat"

    // addToDisplay, addToDisplayAsUser and addToDisplayWithoutInputChannel all
    // start with: the window, its params, its visibility, the display's id.
    private const val PARAMS = 1
    private const val DISPLAY = 3

    /** The screen the container's window is on, which it may change. */
    @Volatile
    private var panel: () -> Int = { Display.DEFAULT_DISPLAY }
    private var installed = false

    /** Once per process, with a window of [host] on the screen; a later call only changes the host. */
    @Synchronized
    fun install(host: Activity) {
        panel = { host.window.decorView.display?.displayId ?: Display.DEFAULT_DISPLAY }
        if (installed || Build.VERSION.SDK_INT > Build.VERSION_CODES.VANILLA_ICE_CREAM) {
            return
        }
        runCatching {
            val session = GuestReflection.getDeclaredField(Class.forName("android.view.WindowManagerGlobal"), "sWindowSession")
                .apply { isAccessible = true }
            val platform = session.get(null) ?: error("no window session yet")
            session.set(null, onThePanel(platform))
        }.onSuccess {
            installed = true
        }.onFailure {
            ArmbatLog.w(TAG, "popups: a guest popup is asked for on the virtual screen: $it")
        }
    }

    private fun onThePanel(platform: Any): Any {
        val type = Class.forName("android.view.IWindowSession")
        return Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, method, args ->
            if (method.name.startsWith("addToDisplay") &&
                (args[PARAMS] as LayoutParams).type in LayoutParams.FIRST_SUB_WINDOW..LayoutParams.LAST_SUB_WINDOW
            ) {
                args[DISPLAY] = panel()
            }
            try {
                method.invoke(platform, *(args ?: emptyArray()))
            } catch (error: InvocationTargetException) {
                throw error.targetException
            }
        }
    }
}
