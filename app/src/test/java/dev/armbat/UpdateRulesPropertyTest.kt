// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class UpdateRulesPropertyTest {
    @Test
    fun versionsOrderAsListsOfNumbers() = forAll { random ->
        val a = List(1 + random.nextInt(4)) { random.nextInt(120) }
        val b = if (random.nextBoolean()) a.dropLast(1) + random.nextInt(120) else List(1 + random.nextInt(4)) { random.nextInt(120) }
        val expected = (0 until 4).map { a.getOrElse(it) { 0 }.compareTo(b.getOrElse(it) { 0 }) }.firstOrNull { it != 0 } ?: 0
        assertEquals("$a against $b", expected, Integer.signum(UpdateRules.compareVersions(a.joinToString("."), "v" + b.joinToString("."))))
    }

    @Test
    fun aCheckIsNeverMutedForLongerThanItsPeriod() = forAll { random ->
        val period = 1L + random.nextInt(100_000)
        val last = random.nextLong(1L shl 40)
        val now = if (random.nextBoolean()) random.nextLong(1L shl 40) else last + random.nextInt(200_000) - 100_000
        if (!UpdateRules.due(last, now, period)) assertTrue("$last $now $period", now in last until last + period)
        assertTrue(UpdateRules.due(last, last + period, period))
    }
}
