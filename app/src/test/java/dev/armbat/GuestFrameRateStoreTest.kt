// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestFrameRateStoreTest {
    private val context = RuntimeEnvironment.getApplication()

    @Test
    fun eachGameKeepsItsOwnRate() {
        GuestFrameRate.store(context, "com.one", 90f)
        GuestFrameRate.store(context, "com.two", 120f)
        assertEquals(90f, GuestFrameRate.stored(context, "com.one"))
        assertEquals(120f, GuestFrameRate.stored(context, "com.two"))
        assertEquals(60f, GuestFrameRate.stored(context, "com.three"))
    }

    @Test
    fun goingBackToTheDefaultUndoesTheChoice() {
        GuestFrameRate.store(context, "com.one", 90f)
        GuestFrameRate.store(context, "com.one", 60f)
        assertEquals(60f, GuestFrameRate.stored(context, "com.one"))
    }
}
