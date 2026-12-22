// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class GuestFrameRateTest {
    private fun mode(id: Int, rate: Float, width: Int = 1440, height: Int = 3168) =
        GuestFrameRate.Mode(id, width, height, rate)

    @Test
    fun takesTheModeOfTheCurrentSize() {
        val small = mode(1, 60f, 1080, 2376)
        val full = mode(4, 60.000004f)
        assertEquals(full, GuestFrameRate.modeAt(60f, mode(5, 120f), listOf(small, mode(5, 120f), full)))
    }

    @Test
    fun aPanelWithoutTheRateGetsNoMode() {
        // 120 Hz would run a guest that steps once per frame at double speed,
        // and a 60 Hz mode of another size would change the resolution.
        val offered = listOf(mode(1, 90f), mode(2, 120f), mode(3, 60f, 1080, 2376))
        assertNull(GuestFrameRate.modeAt(60f, mode(2, 120f), offered))
    }

    @Test
    fun keepsAModeThatAlreadyFits() {
        val current = mode(7, 59.94f)
        assertEquals(current, GuestFrameRate.modeAt(60f, current, listOf(mode(1, 60f), current)))
    }
}
