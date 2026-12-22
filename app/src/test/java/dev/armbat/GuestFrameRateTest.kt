// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class GuestFrameRateTest {
    private fun mode(id: Int, rate: Float, width: Int = 1440, height: Int = 3168) =
        FrameRates.Mode(id, width, height, rate)

    @Test
    fun takesTheModeOfTheCurrentSize() {
        val small = mode(1, 60f, 1080, 2376)
        val full = mode(4, 60.000004f)
        assertEquals(full, FrameRates.modeAt(60f, mode(5, 120f), listOf(small, mode(5, 120f), full)))
    }

    @Test
    fun aPanelWithoutTheRateGetsNoMode() {
        // 120 Hz would run a guest that steps once per frame at double speed,
        // and a 60 Hz mode of another size would change the resolution.
        val offered = listOf(mode(1, 90f), mode(2, 120f), mode(3, 60f, 1080, 2376))
        assertNull(FrameRates.modeAt(60f, mode(2, 120f), offered))
    }

    @Test
    fun keepsAModeThatAlreadyFits() {
        val current = mode(7, 59.94f)
        assertEquals(current, FrameRates.modeAt(60f, current, listOf(mode(1, 60f), current)))
    }

    @Test
    fun offersOnlyRatesThePanelHasAtItsCurrentSize() {
        val offered = listOf(mode(1, 60f), mode(2, 120.00001f), mode(3, 90f, 1080, 2376), mode(4, 144f))
        assertEquals(listOf(60f, 120f), FrameRates.choices(mode(1, 60f), offered, 35))
    }

    @Test
    fun beforeAndroid14OnlyTheDefaultIsOffered() {
        // The guest's screen cannot report another rate there.
        val offered = listOf(mode(1, 60f), mode(2, 90f), mode(3, 120f))
        assertEquals(listOf(60f), FrameRates.choices(mode(2, 90f), offered, 33))
        assertEquals(listOf(60f, 90f, 120f), FrameRates.choices(mode(2, 90f), offered, 34))
    }

    @Test
    fun aStoredRateThePanelNoLongerOffersFallsBackToTheDefault() {
        assertEquals(120f, FrameRates.usable(120f, listOf(60f, 90f, 120f)))
        assertEquals(60f, FrameRates.usable(120f, listOf(60f, 90f)))
    }

    // A panel that starts at 90 Hz and answers each request; returns what the
    // window went through and where the panel ended up.
    private fun retry(rate: Float, multiple: Boolean, answer: (RateRetry.Step) -> Float): Pair<List<RateRetry.Step>, Float> {
        var panel = answer(RateRetry.Step.NOTHING)
        val steps = mutableListOf<RateRetry.Step>()
        repeat(10) {
            val step = RateRetry.next(steps.size, panel, rate, multiple)
            if (step != RateRetry.Step.NOTHING) {
                steps += step
                panel = answer(step)
            }
        }
        return steps to panel
    }

    @Test
    fun aPanelThatObeysIsLeftAlone() {
        for (panel in listOf(60f, 60.000004f, 59.94f)) {
            assertEquals(emptyList<RateRetry.Step>(), retry(60f, true) { panel }.first)
        }
        assertEquals(emptyList<RateRetry.Step>(), retry(90f, true) { 90f }.first)
        assertEquals(emptyList<RateRetry.Step>(), retry(120f, false) { 120.00001f }.first)
    }

    @Test
    fun aRequestIgnoredAtLaunchIsMadeAnew() {
        val (steps, panel) = retry(60f, true) { if (it == RateRetry.Step.ASK_AGAIN) 60f else 90f }
        assertEquals(listOf(RateRetry.Step.ASK_AGAIN), steps)
        assertEquals(60f, panel)
    }

    @Test
    fun aPanelThatRefusesTheRateIsAskedForAMultiple() {
        val (steps, panel) = retry(60f, true) { if (it == RateRetry.Step.ASK_MULTIPLE) 120f else 90f }
        assertEquals(listOf(RateRetry.Step.ASK_AGAIN, RateRetry.Step.ASK_MULTIPLE), steps)
        assertEquals(120f, panel)
    }

    @Test
    fun aPanelThatNeverObeysIsAskedThreeTimesAtMost() {
        for (panel in listOf(90f, 144f, 165f)) {
            assertEquals(
                listOf(RateRetry.Step.ASK_AGAIN, RateRetry.Step.ASK_MULTIPLE, RateRetry.Step.BACK_TO_RATE),
                retry(60f, true) { panel }.first,
            )
            assertEquals(listOf(RateRetry.Step.ASK_AGAIN), retry(60f, false) { panel }.first)
        }
        // Every second refresh of 120 Hz is an even 60: good enough after one try.
        assertEquals(listOf(RateRetry.Step.ASK_AGAIN), retry(60f, true) { 120f }.first)
    }

    @Test
    fun onlyWholeMultiplesCount() {
        assertTrue(RateRetry.isMultiple(120.00001f, 60f))
        assertTrue(RateRetry.isMultiple(119.88f, 60f))
        assertFalse(RateRetry.isMultiple(60f, 60f))
        assertFalse(RateRetry.isMultiple(90f, 60f))
        assertFalse(RateRetry.isMultiple(144f, 60f))
        assertFalse(RateRetry.isMultiple(165f, 60f))
    }
}
