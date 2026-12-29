// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.view.SurfaceView
import android.widget.FrameLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.util.ReflectionHelpers

/**
 * Unity 4's view keeps onDetachedFromWindow to itself, so SurfaceView still
 * counted itself as in the window, and its "first picture is drawn", posted
 * before the view was taken out, asked a parent that was gone.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class GuestSurfacesTest {
    /** Robolectric leaves SurfaceView.onAttachedToWindow out; this is the line of it that counts here. */
    open class Plain(context: Context) : SurfaceView(context) {
        override fun onAttachedToWindow() {
            super.onAttachedToWindow()
            ReflectionHelpers.setField(SurfaceView::class.java, this, "mAttachedToWindow", true)
        }
    }

    /** As Unity 4's: its render thread must live through a pause, so the call does not go on. */
    class Quiet(context: Context) : Plain(context) {
        @Suppress("MissingSuperCall")
        override fun onDetachedFromWindow() = Unit
    }

    private val activity = Robolectric.buildActivity(Activity::class.java).setup().get()
    private val root = FrameLayout(activity).also { activity.setContentView(it) }

    private fun attached(view: SurfaceView): Boolean =
        ReflectionHelpers.getField<Boolean>(view, "mAttachedToWindow")

    /** What Android runs on the main thread once the first picture is there. */
    private fun firstPicture(view: SurfaceView) {
        ReflectionHelpers.callInstanceMethod<Any?>(SurfaceView::class.java, view, "performDrawFinished")
    }

    private fun watched(view: SurfaceView) = view.also {
        root.addView(it)
        GuestSurfaces.watch(root, { 0 }, 60f)
    }

    @Test
    fun aFirstPictureAfterTheViewLeftDoesNotCrash() {
        val view = watched(Quiet(activity))
        assertTrue(attached(view))

        root.removeView(view)

        firstPicture(view)
        assertFalse(attached(view))
    }

    @Test
    fun theViewComesBackAsAnyOther() {
        val view = watched(Quiet(activity))
        repeat(2) {
            root.removeView(view)
            assertFalse(attached(view))
            root.addView(view)
            assertTrue(attached(view))
            firstPicture(view)
        }
        assertEquals(root, view.parent)
    }

    @Test
    fun aViewThatPassesTheCallOnIsLeftAsItIs() {
        val view = watched(Plain(activity))
        root.removeView(view)
        assertFalse(attached(view))
        firstPicture(view)
    }
}
