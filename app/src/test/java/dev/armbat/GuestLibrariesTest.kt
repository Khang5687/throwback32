// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.concurrent.FutureTask
import java.util.function.Supplier

/**
 * Only an ARMv7 file goes to the guest on System.load: an arm64 library the
 * archive also unpacks must still reach the platform, and a file too short to
 * hold a header must not be read past its end.
 */
class GuestLibrariesTest {
    @get:Rule
    val folder = TemporaryFolder()

    private fun header(elfClass: Int, machine: Int): ByteArray {
        val bytes = ByteArray(52)
        bytes[0] = 0x7f
        bytes[1] = 'E'.code.toByte()
        bytes[2] = 'L'.code.toByte()
        bytes[3] = 'F'.code.toByte()
        bytes[4] = elfClass.toByte()
        bytes[5] = 1 // little-endian
        bytes[18] = (machine and 0xff).toByte()
        bytes[19] = (machine shr 8).toByte()
        return bytes
    }

    private fun file(bytes: ByteArray): File = folder.newFile().apply { writeBytes(bytes) }

    @Test
    fun armv7LibraryIsTheGuests() {
        assertTrue(GuestLibraries.isArmElf(file(header(elfClass = 1, machine = 40))))
    }

    @Test
    fun arm64LibraryStaysWithThePlatform() {
        // EM_AARCH64 is 183; its low byte alone is not 40, but a check that
        // read e_machine big-endian or as one byte could still be fooled.
        assertFalse(GuestLibraries.isArmElf(file(header(elfClass = 2, machine = 183))))
        assertFalse(GuestLibraries.isArmElf(file(header(elfClass = 1, machine = 40 + 0x100))))
    }

    @Test
    fun shortOrMissingFileIsNotARMv7() {
        assertFalse(GuestLibraries.isArmElf(file(header(1, 40).copyOf(19))))
        assertFalse(GuestLibraries.isArmElf(File(folder.root, "absent.so")))
    }

    /** A class that asks for a library: by a call, or by reflection ([method]) as Netflix's does. */
    class Asks(private val next: Any, private val method: String) : Supplier<ClassLoader?> {
        @Suppress("UNCHECKED_CAST")
        override fun get(): ClassLoader? =
            if (method.isEmpty()) {
                (next as Supplier<ClassLoader?>).get()
            } else {
                next.javaClass.getMethod(method).apply { isAccessible = true }.invoke(next) as ClassLoader?
            }
    }

    /** An archive's loader that hands the question on. */
    class HandsOn(private val next: Supplier<ClassLoader?>) {
        fun findLibrary(): ClassLoader? = next.get()
    }

    /** A loader of the archive's own, with these two classes on it. */
    private class ArchiveLoader(parent: ClassLoader) : ClassLoader(parent) {
        override fun loadClass(name: String, resolve: Boolean): Class<*> {
            if (name != Asks::class.java.name && name != HandsOn::class.java.name) {
                return super.loadClass(name, resolve)
            }
            return findLoadedClass(name) ?: run {
                val bytes = parent.getResourceAsStream(name.replace('.', '/') + ".class")!!.use { it.readBytes() }
                defineClass(name, bytes, 0, bytes.size)
            }
        }

        fun make(type: Class<*>, vararg arguments: Any): Any =
            loadClass(type.name).constructors.single().newInstance(*arguments)

        @Suppress("UNCHECKED_CAST")
        fun asks(next: Any, method: String) = make(Asks::class.java, next, method) as Supplier<ClassLoader?>
    }

    // Stands where findLibrary of the archive's loader and System.load do: the container's.
    private val container = Supplier { GuestLibraries.walkToRequester() }

    @Test
    fun aLibraryIsLoadedForTheLoaderOfTheClassThatAsks() {
        val parent = javaClass.classLoader!!
        val archive = ArchiveLoader(parent)
        val hidden = ArchiveLoader(parent)
        assertNotSame(archive.loadClass(Asks::class.java.name), hidden.loadClass(Asks::class.java.name))
        for (method in listOf("", "get")) {
            val asks = hidden.asks(container, method)
            assertSame(hidden, asks.get())
            // A class of the archive's further down the stack is not asking.
            assertSame(hidden, archive.asks(asks, method).get())
        }
        // The archive's loader hands a question of the hidden class on.
        assertSame(hidden, hidden.asks(archive.make(HandsOn::class.java, container), "findLibrary").get())
        // On a thread of its own: Gradle's test worker, below this method, has a loader of its own too.
        val alone = FutureTask { container.get() }
        Thread(alone).start()
        assertNull("nobody but the container asks", alone.get())
    }
}
