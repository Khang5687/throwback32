// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** An element of a compiled manifest a test writes; see [document]. */
internal class Node(
    val name: String,
    val attributes: Map<String, Any>,
    val children: List<Node>,
)

internal fun element(
    name: String,
    attributes: Map<String, Any> = emptyMap(),
    vararg children: Node,
): Node = Node(name, attributes, children.toList())

internal fun element(name: String, vararg children: Node): Node =
    Node(name, emptyMap(), children.toList())

/**
 * Encodes a manifest the way aapt does: one string pool, then a start chunk
 * and an end chunk per element, each attribute held as an index into the
 * pool. A Boolean or Int value is typed as one, as a build tool compiles it.
 */
internal fun document(root: Node, utf8: Boolean = false): ByteArray {
    val strings = collect(root)
    val chunks = ByteArrayOutputStream()
    writeNode(chunks, root, strings)
    val pool = stringPool(strings, utf8)
    val out = ByteArrayOutputStream()
    out.i16(XML)
    out.i16(8)
    out.i32(8 + pool.size + chunks.size())
    out.writeBytes(pool)
    chunks.writeTo(out)
    return out.toByteArray()
}

/** [application] as aapt compiles it, with its attributes in Android's namespace, which [document] leaves out. */
internal fun androidManifest(application: Node): ByteArray {
    // The first strings of the pool are the root's: its name, then this attribute and its value.
    val plain = document(element("manifest", mapOf("ns" to "http://schemas.android.com/apk/res/android"), application))
    // Android reads chunks that begin at a multiple of four alone; the pool is the first one, at 8.
    val pool = ByteBuffer.wrap(plain).order(ByteOrder.LITTLE_ENDIAN).getInt(12)
    val bytes = plain.copyOf(8 + pool) + ByteArray(-pool and 3) + plain.copyOfRange(8 + pool, plain.size)
    val data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
    data.putInt(4, bytes.size).putInt(12, pool + (-pool and 3))
    var at = 8
    while (at < bytes.size) {
        if (data.getShort(at).toInt() == 0x0102) {
            for (index in 0 until data.getShort(at + 28)) data.putInt(at + 36 + 20 * index, 2)
        }
        at += data.getInt(at + 4)
    }
    return bytes
}

private fun collect(root: Node): List<String> {
    val strings = ArrayList<String>()
    fun intern(value: String) {
        if (value !in strings) {
            strings += value
        }
    }
    fun walk(node: Node) {
        intern(node.name)
        for ((name, value) in node.attributes) {
            intern(name)
            if (value is String) {
                intern(value)
            }
        }
        node.children.forEach(::walk)
    }
    walk(root)
    return strings
}

private fun writeNode(out: ByteArrayOutputStream, node: Node, strings: List<String>) {
    val attributes = node.attributes.entries.toList()
    val body = ByteArrayOutputStream()
    body.i32(0)
    body.i32(-1)
    body.i32(-1)
    body.i32(strings.indexOf(node.name))
    body.i16(20)
    body.i16(20)
    body.i16(attributes.size)
    body.i16(0)
    body.i16(0)
    body.i16(0)
    for ((name, value) in attributes) {
        val (type, data) = when (value) {
            is Boolean -> TYPE_INT_BOOLEAN to if (value) -1 else 0
            is Int -> TYPE_INT_DECIMAL to value
            else -> TYPE_STRING to strings.indexOf(value)
        }
        body.i32(-1)
        body.i32(strings.indexOf(name))
        body.i32(if (value is String) data else -1)
        body.i16(8)
        body.write(0)
        body.write(type)
        body.i32(data)
    }
    out.chunk(START_ELEMENT, body)

    node.children.forEach { writeNode(out, it, strings) }

    val end = ByteArrayOutputStream()
    end.i32(0)
    end.i32(-1)
    end.i32(-1)
    end.i32(strings.indexOf(node.name))
    out.chunk(END_ELEMENT, end)
}

private fun stringPool(strings: List<String>, utf8: Boolean): ByteArray {
    val data = ByteArrayOutputStream()
    val offsets = IntArray(strings.size)
    strings.forEachIndexed { index, value ->
        offsets[index] = data.size()
        if (utf8) {
            val encoded = value.toByteArray(Charsets.UTF_8)
            data.write(value.length)
            data.write(encoded.size)
            data.writeBytes(encoded)
            data.write(0)
        } else {
            data.i16(value.length)
            data.writeBytes(value.toByteArray(Charsets.UTF_16LE))
            data.i16(0)
        }
    }
    val header = 28
    val dataStart = header + strings.size * 4
    val out = ByteArrayOutputStream()
    out.i16(STRING_POOL)
    out.i16(header)
    out.i32(dataStart + data.size())
    out.i32(strings.size)
    out.i32(0)
    out.i32(if (utf8) UTF8_FLAG else 0)
    out.i32(dataStart)
    out.i32(0)
    offsets.forEach { out.i32(it) }
    data.writeTo(out)
    return out.toByteArray()
}

private fun ByteArrayOutputStream.chunk(type: Int, body: ByteArrayOutputStream) {
    i16(type)
    i16(16)
    // The sixteen-byte header covers the eight bytes written here plus the
    // line number and comment that open the body.
    i32(8 + body.size())
    body.writeTo(this)
}

private fun ByteArrayOutputStream.i16(value: Int) {
    write(value and 0xFF)
    write((value ushr 8) and 0xFF)
}

private fun ByteArrayOutputStream.i32(value: Int) {
    i16(value and 0xFFFF)
    i16((value ushr 16) and 0xFFFF)
}

private const val XML = 0x0003
private const val STRING_POOL = 0x0001
private const val START_ELEMENT = 0x0102
private const val END_ELEMENT = 0x0103
private const val TYPE_STRING = 0x03
private const val TYPE_INT_DECIMAL = 0x10
private const val TYPE_INT_BOOLEAN = 0x12
private const val UTF8_FLAG = 0x100
