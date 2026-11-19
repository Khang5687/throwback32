// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.res.Resources
import android.util.TypedValue
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.util.ReflectionHelpers

/**
 * A guest activity is the container activity's child, and the platform themes
 * a child from its parent's theme. Through GuestLauncher.childThemeOf a guest
 * activity's setTheme has to behave as on a phone, where the activity is
 * top-level: what its theme held stays, and the new style wins.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestChildThemeTest {
    class Parent : Activity() {
        var child: Activity? = null

        override fun getTheme(): Resources.Theme {
            val asking = child
            if (asking != null && GuestLauncher.applyingChildTheme()) {
                GuestLauncher.childThemeOf(asking)?.let { return it }
            }
            return super.getTheme()
        }
    }

    class Child : Activity()

    private fun Resources.Theme.attr(id: Int): TypedValue =
        TypedValue().also { assertTrue("attribute $id unresolved", resolveAttribute(id, it, true)) }

    @Test
    fun aSecondSetThemeKeepsTheFirstAndAppliesTheNewStyleWithForce() {
        val parent = Robolectric.buildActivity(Parent::class.java).create().get()
        val child = Robolectric.buildActivity(Child::class.java).get()
        ReflectionHelpers.setField(child, "mParent", parent)
        parent.child = child

        // Skype's order: the manifest theme, then the app's main theme from
        // onCreate. The overlay sets colours only, so whatever the dialog
        // theme set and the overlay does not must survive, as on a phone.
        child.setTheme(android.R.style.Theme_Material_Light_Dialog)
        child.setTheme(android.R.style.ThemeOverlay_Material_Dark)

        val theme = child.theme
        assertTrue("the first theme was thrown away", theme.attr(android.R.attr.windowIsFloating).data != 0)
        val dark = child.resources.newTheme().apply { applyStyle(android.R.style.ThemeOverlay_Material_Dark, true) }
        assertEquals(
            "the new style did not win over the first one",
            dark.attr(android.R.attr.colorBackground).data,
            theme.attr(android.R.attr.colorBackground).data,
        )
    }
}
