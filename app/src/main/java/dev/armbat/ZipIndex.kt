// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.nio.charset.CharacterCodingException
import java.util.zip.CRC32
import java.util.zip.Inflater
import java.util.zip.InflaterInputStream

/** A run of bytes of an open file: a whole file, or one entry a ZIP stores uncompressed. */
internal class Slice(private val channel: FileChannel, private val start: Long, val size: Long) {

    /** Fills [target] from [position], or throws when the slice ends first. */
    fun read(position: Long, target: ByteBuffer) {
        if (position < 0 || position > size - target.remaining()) {
            throw EOFException("read past the end")
        }
        var at = start + position
        while (target.hasRemaining()) {
            val count = channel.read(target, at)
            if (count < 0) {
                throw EOFException("the file is shorter than it says")
            }
            at += count
        }
    }

    fun bytes(position: Long, count: Int): ByteBuffer =
        ByteBuffer.allocate(count).order(ByteOrder.LITTLE_ENDIAN).also {
            read(position, it)
            it.flip()
        }

    fun slice(position: Long, length: Long): Slice {
        if (position < 0 || length < 0 || position > size - length) {
            throw EOFException("entry outside the file")
        }
        return Slice(channel, start + position, length)
    }

    fun stream(): InputStream = object : InputStream() {
        private var position = 0L
        private val one = ByteArray(1)

        override fun read(): Int = if (read(one, 0, 1) < 0) -1 else one[0].toInt() and 0xFF

        override fun read(target: ByteArray, offset: Int, length: Int): Int {
            if (length == 0) {
                return 0
            }
            val count = minOf(length.toLong(), size - position).toInt()
            if (count <= 0) {
                return -1
            }
            read(position, ByteBuffer.wrap(target, offset, count))
            position += count
            return count
        }
    }
}

/**
 * The table of contents of a ZIP, read through a [Slice].
 *
 * A picked file is a descriptor, not a path the container may open, so
 * java.util.zip.ZipFile cannot read it in place, and ZipInputStream knows an
 * entry only once it gets there. With the table read first, an import knows
 * what a 2 GB .xapk holds and how much room it needs before it writes a byte,
 * and it can look into an APK stored inside without unpacking it.
 */
internal class ZipIndex private constructor(private val data: Slice, val entries: List<Entry>) {

    class Entry(
        val name: String,
        val size: Long,
        val encrypted: Boolean,
        internal val deflated: Boolean,
        internal val packedSize: Long,
        internal val crc: Long,
        internal val header: Long,
    )

    fun find(name: String): Entry? = entries.firstOrNull { it.name == name }

    /** The entry's bytes where they lie in the file, or null when they are compressed. */
    fun stored(entry: Entry): Slice? = if (entry.deflated) null else packed(entry)

    /**
     * The entry's content. Reading it to its end checks length and CRC, so a
     * damaged entry throws and one that grows past its declared size stops.
     */
    fun open(entry: Entry): InputStream = Checked(content(entry), entry)

    /**
     * The first entry that does not read back as the table says, or null.
     * [step] is called between chunks. The packers of some protected games set
     * the encrypted flag or name a method that does not exist, which the
     * platform ignores, so those entries say nothing.
     */
    fun damaged(step: () -> Unit): Entry? {
        val buffer = ByteArray(BUFFER)
        return entries.firstOrNull { entry ->
            if (entry.encrypted || (!entry.deflated && entry.packedSize != entry.size)) {
                return@firstOrNull false
            }
            try {
                open(entry).use { input ->
                    while (input.read(buffer) >= 0) {
                        step()
                    }
                }
                false
            } catch (_: IOException) {
                true
            }
        }
    }

    /**
     * A small entry in memory; one over [limit] throws. Not held to its CRC:
     * the platform does not check a manifest's either.
     */
    fun readBytes(entry: Entry, limit: Int): ByteArray {
        val out = ByteArrayOutputStream()
        content(entry).use { input ->
            val buffer = ByteArray(BUFFER)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) {
                    return out.toByteArray()
                }
                if (out.size() + count > limit) {
                    throw IOException("${entry.name}: too big")
                }
                out.write(buffer, 0, count)
            }
        }
    }

    private fun content(entry: Entry): InputStream {
        val packed = packed(entry).stream()
        return if (entry.deflated) {
            object : InflaterInputStream(packed, Inflater(true), BUFFER) {
                override fun close() {
                    super.close()
                    inf.end()
                }
            }
        } else {
            packed
        }
    }

    private fun packed(entry: Entry): Slice {
        val local = data.bytes(entry.header, LOCAL_HEADER)
        if (local.getInt(0) != LOCAL_MAGIC) {
            throw IOException("${entry.name}: no local header")
        }
        return data.slice(entry.header + LOCAL_HEADER + local.u16(26) + local.u16(28), entry.packedSize)
    }

    private class Checked(private val source: InputStream, private val entry: Entry) : InputStream() {
        private val crc = CRC32()
        private var count = 0L
        private val one = ByteArray(1)

        override fun read(): Int = if (read(one, 0, 1) < 0) -1 else one[0].toInt() and 0xFF

        override fun read(target: ByteArray, offset: Int, length: Int): Int {
            if (length == 0) {
                return 0
            }
            val got = source.read(target, offset, length)
            if (got < 0) {
                if (count != entry.size || crc.value != entry.crc) {
                    throw IOException("${entry.name}: damaged")
                }
                return -1
            }
            crc.update(target, offset, got)
            count += got
            if (count > entry.size) {
                throw IOException("${entry.name}: larger than declared")
            }
            return got
        }

        override fun close() = source.close()
    }

    companion object {
        private const val BUFFER = 1 shl 16
        private const val LOCAL_MAGIC = 0x04034b50
        private const val LOCAL_HEADER = 30
        private const val CENTRAL_MAGIC = 0x02014b50
        private const val CENTRAL_HEADER = 46
        private const val END_MAGIC = 0x06054b50
        private const val END_HEADER = 22
        private const val END64_MAGIC = 0x06064b50
        private const val END64_LOCATOR_MAGIC = 0x07064b50
        private const val END64_LOCATOR = 20
        private const val END64_HEADER = 56
        private const val EXTRA64 = 1
        private const val METHOD_DEFLATED = 8
        private const val MAX_TABLE = 64L shl 20
        private const val U32 = 0xFFFFFFFFL

        /** The table of [data], or null when it is not a readable ZIP. */
        fun open(data: Slice): ZipIndex? = try {
            read(data)
        } catch (_: IOException) {
            null
        } catch (_: IndexOutOfBoundsException) {
            null
        } catch (_: IllegalArgumentException) {
            null
        }

        private fun read(data: Slice): ZipIndex? {
            if (data.size < END_HEADER) {
                return null
            }
            // The end record is the last thing in the file but for a comment
            // of at most 64 KB.
            val tailSize = minOf(data.size, (END_HEADER + 0xFFFF).toLong()).toInt()
            val tailStart = data.size - tailSize
            val tail = data.bytes(tailStart, tailSize)
            val end = (tailSize - END_HEADER downTo 0).firstOrNull {
                tail.getInt(it) == END_MAGIC && it + END_HEADER + tail.u16(it + 20) <= tailSize
            } ?: return null
            var count = tail.u16(end + 10).toLong()
            var size = tail.u32(end + 12)
            var offset = tail.u32(end + 16)
            val locatorAt = tailStart + end - END64_LOCATOR
            if ((count == 0xFFFFL || size == U32 || offset == U32) && locatorAt >= 0) {
                val locator = data.bytes(locatorAt, END64_LOCATOR)
                if (locator.getInt(0) == END64_LOCATOR_MAGIC) {
                    val end64 = data.bytes(locator.getLong(8), END64_HEADER)
                    if (end64.getInt(0) != END64_MAGIC) {
                        return null
                    }
                    count = end64.getLong(32)
                    size = end64.getLong(40)
                    offset = end64.getLong(48)
                }
            }
            if (size !in 0..MAX_TABLE || count !in 0..size / CENTRAL_HEADER) {
                return null
            }
            val table = data.bytes(offset, size.toInt())
            val entries = ArrayList<Entry>(count.toInt())
            var at = 0
            repeat(count.toInt()) {
                if (table.getInt(at) != CENTRAL_MAGIC) {
                    return null
                }
                val nameLength = table.u16(at + 28)
                val extraLength = table.u16(at + 30)
                entries += entry(table, at, nameLength, extraLength)
                at += CENTRAL_HEADER + nameLength + extraLength + table.u16(at + 32)
            }
            return ZipIndex(data, entries)
        }

        private fun entry(table: ByteBuffer, at: Int, nameLength: Int, extraLength: Int): Entry {
            var packedSize = table.u32(at + 20)
            var size = table.u32(at + 24)
            var header = table.u32(at + 42)
            val name = ByteArray(nameLength)
            for (index in name.indices) {
                name[index] = table.get(at + CENTRAL_HEADER + index)
            }
            if (size == U32 || packedSize == U32 || header == U32) {
                var extra = at + CENTRAL_HEADER + nameLength
                val extraEnd = extra + extraLength
                while (extra + 4 <= extraEnd) {
                    if (table.u16(extra) == EXTRA64) {
                        // Only the fields that overflowed are there, in this order.
                        var value = extra + 4
                        if (size == U32) size = table.getLong(value).also { value += 8 }
                        if (packedSize == U32) packedSize = table.getLong(value).also { value += 8 }
                        if (header == U32) header = table.getLong(value)
                        break
                    }
                    extra += 4 + table.u16(extra + 2)
                }
            }
            return Entry(
                name = decode(name),
                size = size,
                encrypted = table.u16(at + 8) and 1 != 0,
                // As the platform reads an APK: whatever is not deflated is stored.
                deflated = table.u16(at + 10) == METHOD_DEFLATED,
                packedSize = packedSize,
                crc = table.u32(at + 16),
                header = header,
            )
        }

        /**
         * UTF-8, or byte for byte when it is not: an archive packed on an old
         * Chinese or Russian Windows keeps its slashes and ASCII parts
         * readable that way, and only those decide anything here.
         */
        private fun decode(name: ByteArray): String = try {
            Charsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(name)).toString()
        } catch (_: CharacterCodingException) {
            String(name, Charsets.ISO_8859_1)
        }

        private fun ByteBuffer.u16(at: Int): Int = getShort(at).toInt() and 0xFFFF

        private fun ByteBuffer.u32(at: Int): Long = getInt(at).toLong() and U32
    }
}
