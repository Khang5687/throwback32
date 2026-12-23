// Modified for Throwback32: suspects() finds the classes that may hold something to rewrite from the raw tables and code.
package dev.armbat

import java.io.File

/**
 * Answers whether a dex file contains any of the path strings or framework
 * class descriptors the container has to rewrite.
 *
 * The answer comes from the dex string table, not from a scan of the whole
 * file: an archive that stores a path in a string it never loads still pays for
 * the rewrite, but an archive with no such string never reaches dexlib2. The
 * table is already the thing the rewriter edits, so this is both the cheapest
 * and the most precise place to look.
 *
 * A malformed dex answers true: the caller then follows the old path and lets
 * dexlib2 report the real problem instead of silently loading a broken file.
 */
internal object GuestDexScan {

    fun containsAny(file: File, prefixes: List<String>): Boolean =
        runCatching { containsAny(file.readBytes(), prefixes) }.getOrDefault(true)

    fun containsAny(bytes: ByteArray, prefixes: List<String>): Boolean {
        // Header: magic, then string_ids_size at 0x38 and string_ids_off at
        // 0x3c in little-endian order.
        if (bytes.size < 0x70 || !hasDexMagic(bytes)) {
            return true
        }
        val count = intAt(bytes, 0x38)
        val table = intAt(bytes, 0x3C)
        if (count < 0 || table < 0x70 || table.toLong() + count.toLong() * 4L > bytes.size) {
            return true
        }
        val needles = prefixes
            .filter { it.isNotEmpty() }
            .map { it.toByteArray(Charsets.US_ASCII) }
        if (needles.isEmpty()) {
            return false
        }
        for (index in 0 until count) {
            val item = intAt(bytes, table + index * 4)
            if (item < 0 || item >= bytes.size) {
                return true
            }
            // string_data_item is a uleb128 utf16 length followed by MUTF-8 and
            // a NUL. The length is not needed; only the bytes are compared.
            var cursor = item
            var shift = 0
            while (true) {
                if (cursor >= bytes.size) {
                    return true
                }
                val byte = bytes[cursor++].toInt() and 0xFF
                if (byte and 0x80 == 0) {
                    break
                }
                shift += 7
                if (shift > 28) {
                    return true
                }
            }
            val start = cursor
            while (cursor < bytes.size && bytes[cursor] != 0.toByte()) {
                cursor++
            }
            if (cursor >= bytes.size) {
                return true
            }
            val length = cursor - start
            for (needle in needles) {
                if (length >= needle.size && matches(bytes, start, needle)) {
                    return true
                }
            }
        }
        return false
    }

    /** What the rewrite changes, by the names a dex holds. All of them are plain ASCII. */
    class Wanted(
        /** A text that begins with one of these, loaded by the code or stored in a static field. */
        val paths: List<String>,
        /** Types whose `new` is changed. */
        val made: Set<String>,
        /** Types some call of which is changed. */
        val called: Set<String>,
        /** Names of methods that are changed on the archive's own types too. */
        val methods: Set<String>,
    )

    /**
     * Which classes of a dex, by their place in its class table, may hold
     * something of `wanted`; null when this cannot tell, and any may.
     *
     * Asking dexlib2 makes an object for every instruction and reads the names
     * of every call: about a second for one dex on a phone, to find a few dozen
     * classes among thousands. This looks the names up once and then compares
     * the numbers in the code. It may name a class too many and never one too
     * few: what it does not know counts as found.
     *
     * `sizes` is the length in bytes of each instruction, 0 for one that is not
     * known. `changes` says of a row of the method table, whose type or name is
     * wanted, whether a call of it is changed.
     */
    fun suspects(bytes: ByteArray, wanted: Wanted, sizes: IntArray, changes: (Int) -> Boolean): BooleanArray? {
        // From 041 on, one header stands before several dex files.
        if (bytes.size < 0x70 || !hasDexMagic(bytes) || bytes[4] != '0'.code.toByte() || bytes[5] !in '3'.code..'4'.code ||
            (bytes[5] == '4'.code.toByte() && bytes[6] != '0'.code.toByte())
        ) {
            return null
        }
        return try {
            Suspects(bytes, wanted, sizes, changes).find()
        } catch (_: RuntimeException) {
            null  // damaged: the full search meets it, or passes it by, as it always did
        }
    }

    private class Suspects(
        private val bytes: ByteArray,
        wanted: Wanted,
        private val sizes: IntArray,
        changes: (Int) -> Boolean,
    ) {
        /** What each text is to [Wanted], as the bits below. */
        private val texts = marks(wanted)
        private val types = rows(0x40, 4).let { (start, count) -> ByteArray(count) { texts[intAt(bytes, start + it * 4)] } }
        private val calls = rows(0x58, 8).let { (start, count) ->
            BooleanArray(count) { row ->
                val at = start + row * 8
                (types[shortAt(at)].toInt() and CALLED != 0 || texts[intAt(bytes, at + 4)].toInt() and METHOD != 0) && changes(row)
            }
        }

        /** Where [uleb] reads on. */
        private var cursor = 0

        fun find(): BooleanArray = rows(0x60, 32).let { (start, count) -> BooleanArray(count) { inClass(start + it * 32) } }

        /** Start and length of the table the header names at `header`. */
        private fun rows(header: Int, size: Int): Pair<Int, Int> {
            val count = intAt(bytes, header)
            val start = intAt(bytes, header + 4)
            if (count < 0 || start < 0 || start + count.toLong() * size > bytes.size) {
                throw IndexOutOfBoundsException()
            }
            return start to count
        }

        private fun marks(wanted: Wanted): ByteArray {
            class Name(text: String, val mark: Int) {
                val letters = text.toByteArray(Charsets.US_ASCII)
            }
            val names = wanted.paths.filter { it.isNotEmpty() }.map { Name(it, PATH) } +
                wanted.made.map { Name(it, MADE) } + wanted.called.map { Name(it, CALLED) } + wanted.methods.map { Name(it, METHOD) }
            val byLetter = Array(256) { letter -> names.filter { it.letters[0].toInt() == letter }.toTypedArray() }
            val (table, count) = rows(0x38, 4)
            return ByteArray(count) { row ->
                var start = intAt(bytes, table + row * 4)
                // The length in UTF-16 stands before the text.
                while (bytes[start++] < 0) Unit
                var mark = 0
                for (name in byLetter[bytes[start].toInt() and 0xFF]) {
                    if (bytes.size - start > name.letters.size && matches(bytes, start, name.letters) &&
                        (name.mark == PATH || bytes[start + name.letters.size] == 0.toByte())
                    ) {
                        mark = mark or name.mark
                    }
                }
                mark.toByte()
            }
        }

        private fun inClass(row: Int): Boolean {
            val values = intAt(bytes, row + 28)
            if (values != 0) {
                cursor = values
                if (inValues()) {
                    return true
                }
            }
            val data = intAt(bytes, row + 24)
            if (data == 0) {
                return false
            }
            cursor = data
            val fields = uleb() + uleb()
            val methods = uleb() + uleb()
            // Each field is its number and its flags.
            repeat(fields * 2) { uleb() }
            repeat(methods) {
                uleb()
                uleb()
                val code = uleb()
                if (code != 0 && inCode(code)) {
                    return true
                }
            }
            return false
        }

        /** The values static fields start with, from [cursor] on. */
        private fun inValues(): Boolean {
            repeat(uleb()) {
                if (inValue()) {
                    return true
                }
            }
            return false
        }

        private fun inValue(): Boolean {
            val head = bytes[cursor++].toInt() and 0xFF
            when (head and 0x1F) {
                0x17 -> {
                    var text = 0
                    for (byte in 0..(head shr 5)) {
                        text = text or ((bytes[cursor++].toInt() and 0xFF) shl (8 * byte))
                    }
                    return texts[text].toInt() and PATH != 0
                }
                0x1C -> return inValues()
                0x1D -> {
                    uleb()
                    repeat(uleb()) {
                        uleb()
                        if (inValue()) {
                            return true
                        }
                    }
                }
                0x1E, 0x1F -> Unit
                else -> cursor += (head shr 5) + 1
            }
            return false
        }

        private fun inCode(item: Int): Boolean {
            var at = item + 16
            val end = at + intAt(bytes, item + 12) * 2L
            while (at < end) {
                val code = bytes[at].toInt() and 0xFF
                when (code) {
                    // nop, or the table of a switch or an array.
                    0 -> when (bytes[at + 1].toInt()) {
                        0 -> Unit
                        1 -> {
                            at += 8 + shortAt(at + 2) * 4
                            continue
                        }
                        2 -> {
                            at += 4 + shortAt(at + 2) * 8
                            continue
                        }
                        3 -> {
                            val size = shortAt(at + 2).toLong() * intAt(bytes, at + 4)
                            if (size !in 0..bytes.size) {
                                return true
                            }
                            at += 8 + (size.toInt() + 1) / 2 * 2
                            continue
                        }
                        else -> return true
                    }
                    CONST_STRING -> if (texts[shortAt(at + 2)].toInt() and PATH != 0) return true
                    CONST_STRING_JUMBO -> if (texts[intAt(bytes, at + 2)].toInt() and PATH != 0) return true
                    NEW_INSTANCE -> if (types[shortAt(at + 2)].toInt() and MADE != 0) return true
                    // The calls, and the same with a range of registers.
                    in 0x6E..0x72, in 0x74..0x78 -> if (calls[shortAt(at + 2)]) return true
                }
                if (sizes[code] == 0) {
                    return true
                }
                at += sizes[code]
            }
            return false
        }

        private fun shortAt(at: Int): Int = (bytes[at].toInt() and 0xFF) or ((bytes[at + 1].toInt() and 0xFF) shl 8)

        private fun uleb(): Int {
            var value = 0
            var shift = 0
            while (true) {
                val byte = bytes[cursor++].toInt()
                value = value or ((byte and 0x7F) shl shift)
                if (byte >= 0) {
                    return value
                }
                shift += 7
            }
        }
    }

    private const val PATH = 1
    private const val MADE = 2
    private const val CALLED = 4
    private const val METHOD = 8

    private const val CONST_STRING = 0x1A
    private const val CONST_STRING_JUMBO = 0x1B
    private const val NEW_INSTANCE = 0x22

    private fun hasDexMagic(bytes: ByteArray): Boolean =
        bytes[0] == 'd'.code.toByte() &&
            bytes[1] == 'e'.code.toByte() &&
            bytes[2] == 'x'.code.toByte() &&
            bytes[3] == '\n'.code.toByte() &&
            bytes[7] == 0.toByte()

    private fun intAt(bytes: ByteArray, offset: Int): Int =
        (bytes[offset].toInt() and 0xFF) or
            ((bytes[offset + 1].toInt() and 0xFF) shl 8) or
            ((bytes[offset + 2].toInt() and 0xFF) shl 16) or
            ((bytes[offset + 3].toInt() and 0xFF) shl 24)

    private fun matches(bytes: ByteArray, start: Int, needle: ByteArray): Boolean {
        for (index in needle.indices) {
            if (bytes[start + index] != needle[index]) {
                return false
            }
        }
        return true
    }
}
