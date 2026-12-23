// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** The app's 60 fps switch from the stored choice to the game's file at its start. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestFpsLimitTest {
    private val context get() = RuntimeEnvironment.getApplication()

    private fun options(packageName: String, limit: Int = 30): File {
        val text = "[\n\"FPSLimit\",\n$limit.0,\n\"FPSLimit\",\n\"[0;99]\"\n]".toByteArray()
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip ->
            val entry = ZipEntry("GameOptions.json")
            entry.method = ZipEntry.STORED
            entry.size = text.size.toLong()
            entry.crc = CRC32().apply { update(text) }.value
            zip.putNextEntry(entry)
            zip.write(text)
        }
        val file = File(GuestStorage.externalFilesDir(packageName), FpsLimit.FILE)
        file.parentFile!!.mkdirs()
        file.writeBytes(out.toByteArray())
        return file
    }

    private fun limit(file: File) = ZipInputStream(file.inputStream()).use {
        it.nextEntry
        String(it.readBytes()).lines()[2]
    }

    @Test
    fun theFileFollowsTheSwitchAndIsLeftAloneUntilItIsTouched() {
        // Another value than the game's 30: a switch never touched must not "put it back".
        val file = options(FpsLimit.PACKAGE, 60)
        val other = file.readBytes()

        GuestFpsLimit.start(context, FpsLimit.PACKAGE)
        assertArrayEquals(other, file.readBytes())

        options(FpsLimit.PACKAGE)
        val own = file.readBytes()
        GuestFpsLimit.store(context, FpsLimit.PACKAGE, true)
        GuestFpsLimit.start(context, FpsLimit.PACKAGE)
        assertEquals("60.0,", limit(file))

        // A fresh download is set again at the next start.
        options(FpsLimit.PACKAGE)
        GuestFpsLimit.start(context, FpsLimit.PACKAGE)
        assertEquals("60.0,", limit(file))

        GuestFpsLimit.store(context, FpsLimit.PACKAGE, false)
        GuestFpsLimit.start(context, FpsLimit.PACKAGE)
        assertArrayEquals(own, file.readBytes())
    }

    @Test
    fun noOtherGamesFileIsTouched() {
        val file = options("com.example.game")
        val own = file.readBytes()
        GuestFpsLimit.store(context, "com.example.game", true)

        GuestFpsLimit.start(context, "com.example.game")

        assertArrayEquals(own, file.readBytes())
    }
}
