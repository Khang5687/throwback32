// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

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
}
