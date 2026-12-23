// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

/**
 * The 60 fps switch's file change ([FpsLimit]). The file it must give is the
 * one `java.util.zip` writes with the other value.
 */
class FpsLimitPropertyTest {
    @get:Rule
    val folder = TemporaryFolder()

    /** GameOptions.json around the limit [value]; [extra] adds settings, [padding] is the indent. */
    private fun json(value: String, padding: String, extra: String = ""): String {
        fun setting(name: String, what: String, range: String) =
            "[\n$padding\"$name\",\n$padding$what,\n$padding\"$name\",\n$padding\"$range\"\n]"
        return "{\n\"profiles\" : { \"GPU\" : [\n${setting("GFXOption", "\"LOW\"", "[;]")},\n" +
            "${setting("FPSLimit", value, "[0;99]")},\n$extra${setting("useShadows", "true", "[;]")}\n] } }"
    }

    private fun zip(method: Int, vararg entries: Pair<String, String>): ByteArray {
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip ->
            for ((name, text) in entries) {
                val bytes = text.toByteArray()
                val entry = ZipEntry(name)
                entry.time = 1_534_244_000_000
                entry.method = method
                if (method == ZipEntry.STORED) {
                    entry.size = bytes.size.toLong()
                    entry.crc = CRC32().apply { update(bytes) }.value
                }
                zip.putNextEntry(entry)
                zip.write(bytes)
                zip.closeEntry()
            }
        }
        return out.toByteArray()
    }

    private fun <T> Random.pick(vararg from: T): T = from[nextInt(from.size)]

    private fun ByteArray.little() = ByteBuffer.wrap(this).order(ByteOrder.LITTLE_ENDIAN)

    /**
     * The game's own layout where it differs from `java.util.zip`'s: an extra
     * field of [extra] bytes in the directory only, and no flags.
     */
    private fun asTheGames(zip: ByteArray, extra: Int, plain: Boolean): ByteArray {
        val directory = zip.little().getInt(zip.size - 6)
        val at = directory + 46 + NAME.length
        val field = ByteArray(extra)
        if (extra >= 4) field.little().putShort(0x000a).putShort((extra - 4).toShort())
        val out = zip.copyOfRange(0, at) + field + zip.copyOfRange(at, zip.size)
        out.little().apply {
            putShort(directory + 30, extra.toShort())
            putInt(out.size - 10, getInt(out.size - 10) + extra)
            if (plain) {
                putShort(6, 0)
                putShort(directory + 8, 0)
            }
        }
        return out
    }

    /** One made-up file with the limit [value], the same for the same seed but for the value. */
    private fun jpk(seed: Int, value: String, extra: String = ""): ByteArray {
        val random = Random(seed)
        val padding = " ".repeat(random.nextInt(30))
        return asTheGames(zip(ZipEntry.STORED, NAME to json(value, padding, extra)), random.pick(0, 36, 36), random.nextBoolean())
    }

    private fun file(bytes: ByteArray): File = File(folder.newFolder(), FpsLimit.FILE).apply { writeBytes(bytes) }

    private val never = FpsLimit.Writer { _, _ -> throw AssertionError("written") }

    @Test
    fun thereAndBackGivesTheSameBytes() = forAll(200) { random ->
        val seed = random.nextInt()
        val (from, to) = listOf(30, 60).shuffled(random)
        val first = jpk(seed, "$from.0")
        val file = file(first)

        assertEquals("FPSLimit $from -> $to", FpsLimit.set(file, to))
        assertArrayEquals(jpk(seed, "$to.0"), file.readBytes())
        // java.util.zip checks the entry's checksum as it reads it.
        ZipInputStream(file.inputStream()).use { assertEquals(NAME, it.nextEntry!!.name); it.readBytes() }
        assertEquals("FPSLimit already $to", FpsLimit.set(file, to, never))
        assertEquals("FPSLimit $to -> $from", FpsLimit.set(file, from))
        assertArrayEquals(first, file.readBytes())
        assertEquals(listOf(FpsLimit.FILE), file.parentFile!!.list()!!.toList())
    }

    /** Cut, longer, compressed, other values, other entries, wrong checksums: not one byte changes. */
    @Test
    fun aFileItDoesNotFullyUnderstandStaysAsItIs() = forAll(800) { random ->
        val seed = random.nextInt()
        val good = jpk(seed, "30.0")
        val text = json("30.0", "  ")
        val directory = good.little().getInt(good.size - 6)
        fun flipped(at: Int) = good.copyOf().also { it[at] = (it[at].toInt() xor (1 shl random.nextInt(8))).toByte() }
        val kind = random.nextInt(9)
        val bad = when (kind) {
            0 -> good.copyOf(random.nextInt(good.size))
            1 -> good + random.nextBytes(1 + random.nextInt(60))
            2 -> zip(ZipEntry.DEFLATED, NAME to text)
            3 -> zip(ZipEntry.STORED, *listOf(NAME to text, "other" to "x").shuffled(random).toTypedArray())
            4 -> zip(ZipEntry.STORED, random.pick("GameOptions.JSON", "gameoptions.json", "other.json") to text)
            5 -> jpk(seed, random.pick("31.0", "3.0", "300.0", "130.0", "30.5", "30", "-30.0", "\"30.0\"", "6e1", ""))
            6 -> random.pick(
                jpk(seed, "30.0", extra = "[ \"FPSLimit\", 30.0, \"FPSLimit\", \"[0;99]\" ],"),
                jpk(seed, "30.0", extra = "[ \"Other\", \"FPSLimit\" ],"),
                zip(ZipEntry.STORED, NAME to text.replace("FPSLimit", "FpsLimit")),
            )
            // The data: its checksum no longer fits.
            7 -> flipped(30 + NAME.length + random.nextInt(directory - 30 - NAME.length))
            // A header: signature, method, checksum or size, in one of the two places, or the end record.
            else -> flipped(
                random.pick(
                    random.nextInt(4), 8 + random.nextInt(2), 14 + random.nextInt(12),
                    directory + random.nextInt(4), directory + 10 + random.nextInt(2), directory + 16 + random.nextInt(12),
                    good.size - 22 + random.nextInt(22),
                ),
            )
        }
        val file = file(bad)
        for (fps in listOf(60, 30)) {
            val said = FpsLimit.set(file, fps, never)
            assertTrue("kind $kind: $said", said!!.contains("left as it is"))
        }
        assertArrayEquals("kind $kind", bad, file.readBytes())
    }

    /** One bit wrong anywhere: untouched, or a whole zip with the other value and nothing else changed. */
    @Test
    fun aDamagedFileIsNeverMadeWorse() = forAll(1500) { random ->
        val good = jpk(random.nextInt(), "30.0")
        val bad = good.copyOf()
        val at = random.nextInt(bad.size)
        bad[at] = (bad[at].toInt() xor (1 shl random.nextInt(8))).toByte()
        val file = file(bad)

        FpsLimit.set(file, 60)

        val after = file.readBytes()
        assertEquals(bad.size, after.size)
        val changed = bad.indices.filter { bad[it] != after[it] }
        if (changed.isEmpty()) return@forAll
        assertTrue("bit at $at, changed $changed", changed.size <= 9)
        ZipInputStream(file.inputStream()).use { zip ->
            assertEquals(NAME, zip.nextEntry!!.name)
            assertTrue("60.0," in String(zip.readBytes()))
        }
    }

    @Test
    fun aSwitchNeverTouchedWritesNothing() = forAll(100) { random ->
        val good = jpk(random.nextInt(), random.pick("30.0", "60.0"))
        val file = file(good)
        assertNull(FpsLimit.set(file, random.pick(0, 1, 45, 120, -30), never))
        assertArrayEquals(good, file.readBytes())
    }

    @Test
    fun aMissingFileIsNotMade() {
        val file = File(folder.newFolder(), FpsLimit.FILE)
        assertEquals("no ${FpsLimit.FILE} yet", FpsLimit.set(file, 60, never))
        assertFalse(file.exists())
    }

    /** The write stops after any number of bytes, by an error or by the process dying: the old file is whole. */
    @Test
    fun aCutWriteLeavesTheOldFileWhole() = forAll(300) { random ->
        val seed = random.nextInt()
        val first = jpk(seed, "30.0")
        val file = file(first)
        val killed = random.nextBoolean()

        val cut = FpsLimit.Writer { into, bytes ->
            into.writeBytes(bytes.copyOf(random.nextInt(bytes.size + 1)))
            assertArrayEquals("the old file while the new one is written", first, file.readBytes())
            throw if (killed) Error("killed") else IOException("no space")
        }
        val said = try {
            FpsLimit.set(file, 60, cut)
        } catch (death: Error) {
            if (death.message != "killed") throw death
            null
        }

        assertArrayEquals(first, file.readBytes())
        if (!killed) {
            assertTrue("$said", "no space" in said!!)
            assertEquals(listOf(FpsLimit.FILE), file.parentFile!!.list()!!.toList())
        }
        // What a killed run left behind does not stop the next start.
        FpsLimit.set(file, 60)
        assertArrayEquals(jpk(seed, "60.0"), file.readBytes())
    }

    private companion object {
        const val NAME = "GameOptions.json"
    }
}
