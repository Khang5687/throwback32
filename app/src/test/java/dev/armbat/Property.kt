// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import kotlin.random.Random

/**
 * A rule that must hold for any input, tried on [cases] made-up ones
 * (tests/property/README.md). A case is its seed, so a failure names the seed
 * and `TB32_PROP_SEEDS=<first>[:<count>]` runs those seeds alone.
 */
internal fun forAll(cases: Int = 500, rule: (Random) -> Unit) {
    val asked = System.getenv("TB32_PROP_SEEDS").orEmpty()
    val first = if (asked.isEmpty()) 1 else asked.substringBefore(':').toInt()
    val count = if (asked.isEmpty()) cases else asked.substringAfter(':', "1").toInt()
    for (seed in first until first + count) {
        try {
            rule(Random(seed))
        } catch (broke: Throwable) {
            throw AssertionError("seed $seed: $broke", broke)
        }
    }
}

/** Text of up to [most] characters: mostly plain, with the ones that break parsers in between. */
internal fun Random.text(most: Int, odd: String = "\u0000\n\r\t\"'\\/ .:%&<>=;|é漢"): String =
    String(CharArray(nextInt(most + 1)) { if (nextInt(4) == 0) odd.random(this) else ('a'..'z').random(this) })
