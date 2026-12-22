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

    @Test
    fun offersOnlyRatesThePanelHasAtItsCurrentSize() {
        val offered = listOf(mode(1, 60f), mode(2, 120.00001f), mode(3, 90f, 1080, 2376), mode(4, 144f))
        assertEquals(listOf(60f, 120f), GuestFrameRate.choices(mode(1, 60f), offered, 35))
    }

    @Test
    fun beforeAndroid14OnlyTheDefaultIsOffered() {
        // The guest's screen cannot report another rate there.
        val offered = listOf(mode(1, 60f), mode(2, 90f), mode(3, 120f))
        assertEquals(listOf(60f), GuestFrameRate.choices(mode(2, 90f), offered, 33))
        assertEquals(listOf(60f, 90f, 120f), GuestFrameRate.choices(mode(2, 90f), offered, 34))
    }

    @Test
    fun aStoredRateThePanelNoLongerOffersFallsBackToTheDefault() {
        assertEquals(120f, GuestFrameRate.usable(120f, listOf(60f, 90f, 120f)))
        assertEquals(60f, GuestFrameRate.usable(120f, listOf(60f, 90f)))
    }
}
