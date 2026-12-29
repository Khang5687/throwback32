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
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** The app's 60 fps switch from the choice, the player's or the list's ([TestedGames]), to the game's file at its start. */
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

        start()
        assertArrayEquals(other, file.readBytes())

        options(FpsLimit.PACKAGE)
        val own = file.readBytes()
        GuestFpsLimit.store(context, FpsLimit.PACKAGE, true)
        start()
        assertEquals("60.0,", limit(file))

        // A fresh download is set again at the next start.
        options(FpsLimit.PACKAGE)
        start()
        assertEquals("60.0,", limit(file))

        GuestFpsLimit.store(context, FpsLimit.PACKAGE, false)
        start()
        assertArrayEquals(own, file.readBytes())
    }

    @Test
    fun theListsSixtyGoesIntoTheFileAndComesOutWhenThePhoneIsTooSlow() {
        phone(performanceClass = 35)
        val file = options(FpsLimit.PACKAGE)
        val own = file.readBytes()
        start(TESTED)
        assertEquals("60.0,", limit(file))

        TestedSettings.tooSlow(context, TestedSetting.SIXTY_FPS, FpsLimit.PACKAGE)
        start(TESTED)
        assertArrayEquals(own, file.readBytes())
    }

    /** A speed of 30 in the run that downloads the file is no sign of a slow phone. */
    @Test
    fun theRunThatDownloadsTheFileDrawsThirty() {
        phone(performanceClass = 35)
        assertTrue(start(TESTED).tested)
        assertFalse(GuestFpsLimit.inUse(FpsLimit.PACKAGE))
        val file = options(FpsLimit.PACKAGE)
        val own = file.readBytes()
        assertFalse(GuestFpsLimit.inUse(FpsLimit.PACKAGE))
        assertArrayEquals("only looked at", own, file.readBytes())
        assertEquals(listOf(file), file.parentFile!!.listFiles()!!.toList())

        start(TESTED)
        assertTrue(GuestFpsLimit.inUse(FpsLimit.PACKAGE))
    }

    private fun start(versionCode: Long = 1) = GuestFpsLimit.start(context, FpsLimit.PACKAGE, versionCode)

    @Test
    fun noOtherGamesFileIsTouched() {
        val file = options("com.example.game")
        val own = file.readBytes()
        GuestFpsLimit.store(context, "com.example.game", true)

        GuestFpsLimit.start(context, "com.example.game", 1)

        assertArrayEquals(own, file.readBytes())
    }

    private companion object {
        /** The version of Asphalt 8 on the list. */
        const val TESTED = 39029L
    }
}
