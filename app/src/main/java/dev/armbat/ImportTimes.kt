// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

/** Where the time of an import goes, for the log. One thread; a part inside another one counts for itself only. */
internal class ImportTimes(private val clock: () -> Long = System::nanoTime) {
    enum class Part { LOOK, UNPACK, COPY, CHECK, RENAME }

    private val spent = LongArray(Part.entries.size)
    private var current: Part? = null
    private var since = 0L

    fun <T> measure(part: Part, action: () -> T): T {
        val outer = switch(part)
        try {
            return action()
        } finally {
            switch(outer)
        }
    }

    private fun switch(next: Part?): Part? {
        val now = clock()
        val last = current
        if (last != null) {
            spent[last.ordinal] += now - since
        }
        since = now
        current = next
        return last
    }

    /** "look 3 ms, unpack 0 ms, copy 120 ms, check 9 ms, rename 1 ms". */
    override fun toString(): String =
        Part.entries.joinToString { "${it.name.lowercase()} ${spent[it.ordinal] / 1_000_000} ms" }
}
