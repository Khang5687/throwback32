// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** When a tested heavy setting is too much for the phone ([SlowGame]). */
class SlowGameTest {
    private val judge = SlowGame.Judge()
    private var frames = 0
    private var now = 5_000L

    init {
        judge.at(frames, now)
    }

    /** Plays [seconds] at [fps]; the second at which the game was called too slow, or null. */
    private fun play(seconds: Int, fps: Int): Int? {
        for (second in 1..seconds) {
            frames += fps
            now += 1_000
            if (judge.at(frames, now)) return second
        }
        return null
    }

    @Test
    fun aRaceBelowTheRateIsTooSlow() {
        assertNull("the first minute is not judged", play(60, 5))
        // Two minutes of play are needed before anything is said.
        assertEquals(120, play(600, 40))
    }

    @Test
    fun aSlowRaceAfterALongMenuCounts() {
        assertNull(play(600, 60))
        assertEquals(61, play(120, 35))
    }

    /** Asphalt 8 at 60 fps on the OnePlus 13: seconds of 28 to 50 fps now and then, one loading of 6 s. */
    @Test
    fun hitchesAndLoadingOnAPhoneThatHoldsItAreFine() {
        assertNull(play(65, 30))
        repeat(20) {
            assertNull(play(18, 60))
            assertNull(play(2, 40))
            assertNull(play(6, 9))
        }
    }

    @Test
    fun loadingPicturesAndStillMenusSayNothing() {
        assertNull(play(60, 60))
        assertNull(play(1_000, 5))
        assertNull(play(1_000, 0))
    }

    @Test
    fun theTimeAwayIsNoPlay() {
        assertNull(play(60, 60))
        repeat(50) {
            judge.away()
            // Back after a minute with a handful of frames drawn meanwhile.
            now += 60_000
            frames += 900
            assertFalse(judge.at(frames, now))
            assertNull(play(5, 60))
        }
    }

    @Test
    fun aLateReadingIsMeasuredOverItsOwnTime() {
        assertNull(play(60, 60))
        repeat(200) {
            now += 2_500
            frames += 150
            assertFalse("60 a second, read late", judge.at(frames, now))
        }
    }

    @Test
    fun theCounterMayWrap() {
        frames = Int.MAX_VALUE - 60 * 70
        judge.away()
        judge.at(frames, now)
        assertNull(play(200, 60))
        assertTrue(frames < 0)
    }
}
