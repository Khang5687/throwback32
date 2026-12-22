// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import kotlin.math.abs
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** A game that steps once per frame runs at the right speed: the panel is asked for its rate or for nothing. */
class GuestFrameRatePropertyTest {
    private val sizes = listOf(1440 to 3168, 1080 to 2376, 3168 to 1440)

    private fun Random.mode(id: Int): GuestFrameRate.Mode {
        val (width, height) = sizes.random(this)
        val rate = listOf(30f, 60f, 60f, 90f, 120f, 144f).random(this) + listOf(0f, 0.000004f, -0.06f, 0.05f).random(this)
        return GuestFrameRate.Mode(id, width, height, rate)
    }

    @Test
    fun theModeAskedForHasTheRateAndTheSize() = forAll { random ->
        val offered = List(1 + random.nextInt(8)) { random.mode(it + 1) }
        val current = offered.random(random)
        val rate = listOf(60f, 90f, 120f).random(random)
        val fits = offered.filter { it.width == current.width && it.height == current.height && abs(it.rate - rate) < 1 }
        val mode = GuestFrameRate.modeAt(rate, current, offered)
        if (fits.isEmpty()) assertNull("$mode", mode) else assertTrue("$mode of $fits", mode in fits)
        if (current in fits) assertEquals("nothing to change", current, mode)
    }

    /** The guest is told the rate it was given, so that rate is always one the panel has. */
    @Test
    fun theRateOfARunIsOneThePanelHas() = forAll { random ->
        val offered = List(1 + random.nextInt(8)) { random.mode(it + 1) }
        val current = offered.random(random)
        val sdk = listOf(31, 33, 34, 36).random(random)
        val choices = GuestFrameRate.choices(current, offered, sdk)
        val chosen = GuestFrameRate.usable(listOf(60f, 90f, 120f, 144f, 0f).random(random), choices)
        for (rate in choices + chosen) {
            if (rate == GuestFrameRate.RATE) continue
            assertTrue("a virtual screen says 60 before Android 14", sdk >= 34)
            assertTrue("$rate of $offered", offered.any { it.width == current.width && it.height == current.height && abs(it.rate - rate) < 1 })
        }
        assertEquals("the default first, each once", (choices + 60f).distinct().sorted(), choices)
    }
}
