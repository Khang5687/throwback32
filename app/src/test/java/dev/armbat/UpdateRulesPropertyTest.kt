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

    /** A tag made of a date and time is a number too, longer than an Int holds. */
    @Test
    fun longNumbersOrderAsNumbers() = forAll { random ->
        val (a, b) = List(2) { random.nextLong(if (random.nextBoolean()) 200L else 100_000_000_000_000L) }
        val before = "v0.${random.nextInt(3)}."
        assertEquals("$a against $b", a.compareTo(b), Integer.signum(UpdateRules.compareVersions("$before$a", "$before$b")))
    }

    /** Of three versions, however they are written, none is newer than itself by a detour. */
    @Test
    fun versionsHaveOneOrder() = forAll { random ->
        val (a, b, c) = List(3) {
            List(1 + random.nextInt(3)) { listOf("0", "1", "2", "10", "01", "rc1", "", "2b", "x").random(random) }
                .joinToString(listOf(".", "-", "+").random(random))
        }
        fun order(x: String, y: String) = Integer.signum(UpdateRules.compareVersions(x, y))
        assertEquals("$a, $b", order(a, b), -order(b, a))
        assertEquals(0, order(a, a))
        if (order(a, b) >= 0 && order(b, c) >= 0) assertTrue("$a, $b, $c", order(a, c) >= 0)
    }

    /** The asset's name and the line in the notes read back, in notes of any other text and with GitHub's line ends. */
    @Test
    fun aReleaseReadsBack() = forAll { random ->
        val version = List(3) { random.nextInt(30) }.joinToString(".") + listOf("", "-rc1", "-nightly-2").random(random)
        val code = random.nextInt(Int.MAX_VALUE)
        assertEquals(version to code, UpdateRules.versionOf("armbat-$version-$code" + listOf("", "-unsigned").random(random) + ".apk"))
        val commit = String(CharArray(7 + random.nextInt(34)) { "0123456789abcdef".random(random) })
        val end = listOf("\n", "\r\n").random(random)
        val line = listOf("build: ", "- build: ", "* build:").random(random) + commit.uppercase()
        val noise = List(random.nextInt(4)) { listOf("fixes", "rebuild: 1234567", "build: soon", "the build: abcdef1 is out", "").random(random) }
        assertEquals(commit, UpdateRules.buildId((noise + line + List(random.nextInt(2)) { "more" }).joinToString(end)))
        assertTrue(UpdateRules.sameBuild(commit, commit.take(7 + random.nextInt(commit.length - 6))))
    }
}
