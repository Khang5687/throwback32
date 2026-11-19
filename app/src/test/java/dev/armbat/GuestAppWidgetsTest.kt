// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ComponentName
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Proxy

/**
 * The platform's widget service refuses a ComponentName in a package the
 * caller's uid does not own, and an archive's own providers are such names:
 * VLC's MainActivity asks getAppWidgetIds for them and died of the
 * SecurityException. The guest's widget service answers them as for an app
 * with no widgets placed and leaves every other call to the platform.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestAppWidgetsTest {
    private val type = Class.forName("com.android.internal.appwidget.IAppWidgetService")
    private val asked = mutableListOf<String>()

    // The platform's service as it behaves for an uninstalled archive.
    private val platform = Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, method, args ->
        val provider = args?.firstOrNull { it is ComponentName } as ComponentName?
        asked += method.name
        if (provider?.packageName == GUEST) {
            throw SecurityException("Package $GUEST does not belong to 10411")
        }
        when (method.name) {
            "getAppWidgetIds" -> intArrayOf(7)
            else -> null
        }
    }

    private val service = GuestAppWidgets.wrap(type, platform, GUEST)

    private fun ids(provider: ComponentName): IntArray =
        type.getMethod("getAppWidgetIds", ComponentName::class.java).invoke(service, provider) as IntArray

    @Test
    fun archivesOwnProvidersHaveNoWidgets() {
        assertArrayEquals(IntArray(0), ids(ComponentName(GUEST, "$GUEST.widget.Black")))
        assertTrue(asked.isEmpty())
    }

    @Test
    fun otherProvidersAreThePlatformsAnswer() {
        assertArrayEquals(intArrayOf(7), ids(ComponentName("com.example.other", "com.example.other.W")))
        assertEquals(listOf("getAppWidgetIds"), asked)
    }

    @Test
    fun platformFailuresReachTheCallerUnwrapped() {
        val failing = GuestAppWidgets.wrap(type, platform, "com.example.other")
        val thrown = runCatching {
            type.getMethod("getAppWidgetIds", ComponentName::class.java)
                .invoke(failing, ComponentName(GUEST, "$GUEST.widget.Black"))
        }.exceptionOrNull()
        assertTrue(thrown is InvocationTargetException && thrown.targetException is SecurityException)
    }

    private companion object {
        const val GUEST = "org.videolan.vlc"
    }
}
