// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.lang.reflect.Field
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** What stands in for two platform calls a guest makes: Class.getDeclaredField and System.load. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestReflectionPropertyTest {
    @Suppress("unused")
    private class Own(val shown: Int)

    // ca28a23: only a field the platform's own class hides is looked up again; any other answer is Class.getDeclaredField's.
    @Test
    fun aFieldIsTheOneThePlatformAnswersOrTheHiddenOne() = forAll(1500) { random ->
        val before = GuestReflection.trusted
        val type = listOf(String::class.java, Thread::class.java, ArrayList::class.java, Own::class.java, File::class.java, IntArray::class.java, Test::class.java).random(random)
        val declared = type.declaredFields.map { it.name }
        val name = (declared + listOf("hidden", "", "shown", random.text(6))).random(random)
        val hidden: Field? = if (random.nextBoolean()) Own::class.java.getDeclaredField("shown") else null
        val asked = ArrayList<Pair<Class<*>, String>>()
        GuestReflection.trusted = { owner, field ->
            asked += owner to field
            hidden
        }
        try {
            val answer = runCatching { GuestReflection.getDeclaredField(type, name) }
            val platform = type != Own::class.java && type != Test::class.java
            if (name in declared) {
                assertEquals(type.getDeclaredField(name), answer.getOrThrow())
            } else if (platform && hidden != null) {
                assertSame(hidden, answer.getOrThrow())
            } else {
                assertTrue("$answer", answer.exceptionOrNull() is NoSuchFieldException)
            }
            assertEquals(if (name !in declared && platform) listOf(type to name) else emptyList<Any>(), asked)
        } finally {
            GuestReflection.trusted = before
        }
    }

    /** The first bytes of a library, right or wrong in one or two places, or cut. */
    private fun header(random: Random): ByteArray {
        val bytes = ByteBuffer.allocate(52).order(ByteOrder.LITTLE_ENDIAN)
        bytes.put(byteArrayOf(0x7f, 0x45, 0x4c, 0x46, 1, 1, 1)).position(16)
        bytes.putShort(3).putShort(40).putInt(1)
        val all = bytes.array()
        repeat(random.nextInt(3)) {
            val at = if (random.nextInt(4) == 0) random.nextInt(52) else listOf(0, 1, 2, 3, 4, 5, 18, 19).random(random)
            all[at] = listOf(0, 1, 2, 3, 40, 62, 183, random.nextInt()).random(random).toByte()
        }
        return if (random.nextInt(4) == 0) all.copyOf(random.nextInt(24)) else all
    }

    // ac1d3fe: a 32-bit little-endian ARM library is the guest's to load, from any path; all other files are the platform's.
    @Test
    fun aLibraryGoesToTheWorldThatCanRunIt() = forAll(500) { random ->
        val file = File.createTempFile("prop", ".so")
        try {
            val bytes = header(random)
            file.writeBytes(bytes)
            val fields = if (bytes.size < 20) null else ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val arm = fields != null && fields.getInt(0) == 0x464c457f && fields.get(4).toInt() == 1 && fields.get(5).toInt() == 1 && fields.getShort(18).toInt() == 40
            assertEquals(bytes.joinToString { "%02x".format(it) }, arm, GuestLibraries.isArmElf(file))
            // The archive's libraries are mapped already, and known by their file name in any folder.
            val listed = random.nextInt(3) == 0
            GuestLibraries.archive = setOf("libother.so", if (listed) file.name else "x${file.name}")
            val missing = random.nextInt(4) == 0
            val path = if (missing) "/nowhere/${file.name}" else file.path
            val error = runCatching { if (random.nextBoolean()) GuestLibraries.load(path) else GuestLibraries.load(Runtime.getRuntime(), path) }.exceptionOrNull()
            // No native library here: a load by the container dies in GuestNatives, one by the platform in System.load.
            val container = error is NoClassDefFoundError || error is ExceptionInInitializerError || error?.message.orEmpty().contains("armbat_jni")
            assertEquals("$path: $error", listed || arm && !missing, container)
        } finally {
            GuestLibraries.archive = emptySet()
            file.delete()
        }
    }
}
