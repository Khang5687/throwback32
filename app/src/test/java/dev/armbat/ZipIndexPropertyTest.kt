// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.util.zip.CRC32
import java.util.zip.Deflater
import java.util.zip.ZipFile
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** Our ZIP table against the JDK's, on archives with every field a packer may choose. */
class ZipIndexPropertyTest {

    /** Names, sizes and bytes are the JDK's, zip64 or not, wherever in a file the archive lies. */
    @Test
    fun anArchiveReadsAsTheJdkReadsIt() = forAll { random ->
        val archive = packed(random.entries(), random.bytes(random.nextInt(40)), end64 = random.nextInt(3) == 0)
        val before = random.bytes(random.nextInt(200))
        inFile(archive) { file ->
            inFile(before + archive + random.bytes(random.nextInt(200))) { host ->
                ZipFile(file).use { jdk ->
                    FileInputStream(host).use { stream ->
                        val ours = ZipIndex.open(Slice(stream.channel, before.size.toLong(), archive.size.toLong()))!!
                        val expected = jdk.entries().toList()
                        assertEquals(expected.map { it.name to it.size }, ours.entries.map { it.name to it.size })
                        for ((theirs, entry) in expected.zip(ours.entries)) {
                            val content = jdk.getInputStream(theirs).use { it.readBytes() }
                            assertArrayEquals(content, ours.open(entry).use { it.readBytes() })
                            assertArrayEquals(content, ours.readBytes(ours.find(theirs.name)!!, content.size))
                            ours.stored(entry)?.let { assertArrayEquals(content, it.stream().readBytes()) }
                        }
                    }
                }
            }
        }
    }

    /**
     * A flipped bit, a cut or a false size: an entry that reads to its end is
     * one that was packed, and nothing past a declared size is handed over.
     */
    @Test
    fun damageIsNeverHandedOverAsContent() {
        var refused = 0
        var read = 0
        forAll { random ->
            var entries = random.entries()
            val liar = random.nextInt(4) == 0 && entries.isNotEmpty()
            if (liar) {
                val at = random.nextInt(entries.size)
                entries = entries.mapIndexed { index, entry ->
                    if (index != at) entry else Packed(entry.name, ByteArray(200_000), true, claim = random.nextLong(400_000))
                }
            }
            var archive = packed(entries, end64 = random.nextInt(3) == 0)
            if (!liar) archive = random.damaged(archive)
            inFile(archive) { file ->
                FileInputStream(file).use { stream ->
                    val index = ZipIndex.open(Slice(stream.channel, 0, file.length())) ?: return@inFile
                    for (entry in index.entries) {
                        var count = 0L
                        val content = Bytes()
                        val whole = try {
                            index.open(entry).use { input ->
                                val buffer = ByteArray(5000)
                                while (true) {
                                    val got = input.read(buffer)
                                    if (got < 0) break
                                    count += got
                                    content.write(buffer, 0, got)
                                }
                            }
                            true
                        } catch (_: IOException) {
                            false
                        }
                        assertTrue("$count bytes of ${entry.size}", count <= maxOf(entry.size, 0))
                        if (whole) read++ else refused++
                        if (whole) {
                            assertEquals(entry.size, count)
                            val bytes = content.toByteArray()
                            assertTrue("${entry.name}: other bytes", entries.any { it.content.contentEquals(bytes) })
                        }
                    }
                }
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) {
            assertTrue("$refused refused, $read read", refused > 100 && read > 100)
        }
    }

    private fun Random.entries(): List<Packed> = List(nextInt(9)) { index ->
        val name = listOf("lib/armeabi-v7a/", "assets/", "Android/obb/", "").random(this) + text(9, odd = "é漢 ._-") + index
        Packed(
            name = name,
            content = if (nextBoolean()) bytes(nextInt(3000)) else ByteArray(nextInt(20_000)) { (it / 97).toByte() },
            deflated = nextBoolean(),
            wide = nextInt(8),
            descriptor = nextInt(4) == 0,
            localExtra = nextInt(20),
            comment = ByteArray(nextInt(4)) { 'c'.code.toByte() },
        )
    }
}

internal fun Random.bytes(count: Int): ByteArray = nextBytes(count)

/** [archive] with one to three bits flipped or its end cut off, more often in the headers than their share of it. */
internal fun Random.damaged(archive: ByteArray): ByteArray {
    if (nextInt(5) == 0) return archive.copyOf(nextInt(archive.size))
    val bytes = archive.copyOf()
    repeat(nextInt(1, 4)) {
        val at = if (nextBoolean()) nextInt(bytes.size) else bytes.size - 1 - nextInt(minOf(bytes.size, 300))
        bytes[at] = (bytes[at].toInt() xor (1 shl nextInt(8))).toByte()
    }
    return bytes
}

/** A folder of a test's own; in memory where the computer has that, as an import syncs its journal to the disk. */
internal fun <T> inFolder(use: (File) -> T): T {
    val memory = File("/dev/shm").takeIf { it.isDirectory && it.canWrite() }
    val folder = File.createTempFile("tb32-prop", "", memory).apply { delete(); mkdirs() }
    try {
        return use(folder)
    } finally {
        folder.deleteRecursively()
    }
}

private fun inFile(content: ByteArray, use: (File) -> Unit) = inFolder { folder ->
    use(File(folder, "file").apply { writeBytes(content) })
}

/**
 * An entry for [packed]. The bits of [wide] put its size, packed size and
 * offset into the zip64 field; [claim] is a false size for the table.
 */
internal class Packed(
    val name: String,
    val content: ByteArray,
    val deflated: Boolean = false,
    val wide: Int = 0,
    val descriptor: Boolean = false,
    val localExtra: Int = 0,
    val comment: ByteArray = ByteArray(0),
    val claim: Long? = null,
)

/** A ZIP of [entries], written field by field: java.util.zip never writes zip64 for a small one. */
internal fun packed(entries: List<Packed>, comment: ByteArray = ByteArray(0), end64: Boolean = false): ByteArray {
    val out = Bytes()
    val table = Bytes()
    for (entry in entries) {
        val name = entry.name.toByteArray()
        val data = if (entry.deflated) deflated(entry.content) else entry.content
        val crc = CRC32().apply { update(entry.content) }.value.toInt()
        val size = entry.claim ?: entry.content.size.toLong()
        val wide = if (size !in 0 until 0xFFFFFFFFL) entry.wide or 1 else entry.wide
        val flags = 0x800 or if (entry.descriptor) 8 else 0
        val method = if (entry.deflated) 8 else 0
        val offset = out.size()
        val known = !entry.descriptor

        out.i32(0x04034b50).i16(20).i16(flags).i16(method).i16(0).i16(0x21)
        out.i32(if (known) crc else 0).i32(if (known) data.size else 0).i32(if (known) entry.content.size else 0)
        // Padding, as zipalign adds it: only the local header says how much.
        out.i16(name.size).i16(entry.localExtra).write(name)
        out.write(ByteArray(entry.localExtra))
        out.write(data)
        if (!known) out.i32(0x08074b50).i32(crc).i32(data.size).i32(entry.content.size)

        val fields = Bytes()
        if (wide and 1 != 0) fields.i64(size)
        if (wide and 2 != 0) fields.i64(data.size.toLong())
        if (wide and 4 != 0) fields.i64(offset.toLong())
        // Another tool's field first: the zip64 one is found by its id.
        val extra = Bytes().i16(0x7075).i16(3).i8(1).i8(0).i8(1)
        if (fields.size() > 0) extra.i16(1).i16(fields.size()).write(fields.toByteArray())
        table.i32(0x02014b50).i16(45).i16(45).i16(flags).i16(method).i16(0).i16(0x21).i32(crc)
        table.i32(if (wide and 2 != 0) -1 else data.size).i32(if (wide and 1 != 0) -1 else size.toInt())
        table.i16(name.size).i16(extra.size()).i16(entry.comment.size).i16(0).i16(0).i32(0)
        table.i32(if (wide and 4 != 0) -1 else offset).write(name)
        table.write(extra.toByteArray())
        table.write(entry.comment)
    }
    val start = out.size()
    out.write(table.toByteArray())
    if (end64) {
        val at = out.size()
        out.i32(0x06064b50).i64(44).i16(45).i16(45).i32(0).i32(0)
        out.i64(entries.size.toLong()).i64(entries.size.toLong()).i64(table.size().toLong()).i64(start.toLong())
        out.i32(0x07064b50).i32(0).i64(at.toLong()).i32(1)
    }
    out.i32(0x06054b50).i16(0).i16(0)
    out.i16(if (end64) -1 else entries.size).i16(if (end64) -1 else entries.size)
    out.i32(if (end64) -1 else table.size()).i32(if (end64) -1 else start)
    out.i16(comment.size).write(comment)
    return out.toByteArray()
}

private fun deflated(content: ByteArray): ByteArray {
    val deflater = Deflater(6, true)
    try {
        deflater.setInput(content)
        deflater.finish()
        val out = Bytes()
        val buffer = ByteArray(8192)
        while (!deflater.finished()) {
            out.write(buffer, 0, deflater.deflate(buffer))
        }
        return out.toByteArray()
    } finally {
        deflater.end()
    }
}
