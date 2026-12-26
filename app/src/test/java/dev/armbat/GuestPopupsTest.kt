// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.view.WindowManager.LayoutParams
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
import java.lang.reflect.Proxy

/**
 * Android up to 15 looks for a popup's activity on the screen its window manager names. A game's names the virtual screen,
 * and its activity is on the panel: BadTokenException out of every popup, menu and spinner.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 32, 33, 34, 35])
class GuestPopupsTest {
    private val host = Robolectric.buildActivity(Activity::class.java).setup().get()
    private val session = Class.forName("android.view.WindowManagerGlobal").getDeclaredField("sWindowSession").apply { isAccessible = true }
    private val type = Class.forName("android.view.IWindowSession")

    // What Android was asked last.
    private lateinit var asked: Array<Any?>

    /** ViewRootImpl.setView's call: a window of [kind] on the screen [display]. */
    private fun Method.add(kind: Int, display: Int): Any? {
        val args = parameterTypes.map { if (it == Int::class.javaPrimitiveType) 7 as Any? else null }.toTypedArray()
        args[1] = LayoutParams(kind)
        args[3] = display
        return invoke(session.get(null), *args)
    }

    @Test
    fun aPopupIsAskedForWhereItsParentIs() {
        val panel = host.window.decorView.display.displayId
        val virtual = panel + 5
        val broken = IllegalStateException("the window manager's own")
        val platform = Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, method, args ->
            asked = args ?: emptyArray()
            if (method.name == "asBinder") throw broken
            if (method.returnType == Int::class.javaPrimitiveType) 3 else null
        }
        session.set(null, platform)
        GuestPopups.install(host)

        val adds = type.methods.filter { it.name.startsWith("addToDisplay") }
        assertTrue("$adds", adds.any { it.name == "addToDisplayAsUser" })
        for (add in adds) {
            // The two arguments the platform's own interface has there (IWindowSession.aidl).
            assertEquals(LayoutParams::class.java, add.parameterTypes[1])
            assertEquals(Int::class.javaPrimitiveType, add.parameterTypes[3])
            for (popup in listOf(LayoutParams.TYPE_APPLICATION_PANEL, LayoutParams.TYPE_APPLICATION_SUB_PANEL, LayoutParams.LAST_SUB_WINDOW)) {
                assertEquals("the answer is passed on", 3, add.add(popup, virtual))
                assertEquals("${add.name} $popup", panel, asked[3])
            }
            // A dialog's token names its screen, and an overlay belongs where the game wants it.
            for (window in listOf(LayoutParams.TYPE_APPLICATION, LayoutParams.TYPE_APPLICATION_OVERLAY)) {
                add.add(window, virtual)
                assertEquals("${add.name} $window", virtual, asked[3])
                assertEquals("the rest is left alone", 7, asked[2])
            }
        }
        val thrown = assertThrows(InvocationTargetException::class.java) { type.getMethod("asBinder").invoke(session.get(null)) }
        assertSame(broken, thrown.cause)
    }
}
