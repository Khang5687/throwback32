// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test

/**
 * A crash report carries the container's log lines; what a game or a user put
 * into them that names a person or their files must not leave the phone, and
 * what a developer needs (times, addresses, versions, guest paths) must stay.
 */
class CrashRedactionTest {
    private fun clean(text: String) = CrashRedaction.line(text)

    @Test
    fun emailAddressesGo() {
        assertEquals("signed in as <email> ok", clean("signed in as jane.doe+games@example.co.uk ok"))
    }

    @Test
    fun accountNamesGo() {
        assertEquals("Account {name=<redacted>, type=com.google}", clean("Account {name=jane, type=com.google}"))
        assertEquals("accountName=<redacted> next", clean("accountName=JaneDoe42 next"))
        assertEquals("user: <redacted>, level 3", clean("user: \"Jane Doe\", level 3"))
        assertEquals("authAccount = <redacted>", clean("authAccount = player_one"))
    }

    @Test
    fun phoneNumbersGo() {
        assertEquals("call <phone> now", clean("call +84 912 345 678 now"))
        assertEquals("sms to <phone>", clean("sms to 555-123-4567"))
        assertEquals("open tel:<phone>", clean("open tel:+15551234567"))
        assertEquals("imei <number>", clean("imei 356938035643809"))
    }

    @Test
    fun theUsersOwnFilesGoButAppFoldersStay() {
        assertEquals("open /storage/emulated/0/<media>", clean("open /storage/emulated/0/DCIM/Camera/IMG_0001.jpg"))
        assertEquals("open /sdcard/<media>", clean("open /sdcard/Download/x.pdf"))
        assertEquals("obb /storage/emulated/0/Android/obb/com.x/main.1.com.x.obb", clean("obb /storage/emulated/0/Android/obb/com.x/main.1.com.x.obb"))
        assertEquals("root /sdcard/armbat-b2/com.x/files", clean("root /sdcard/armbat-b2/com.x/files"))
        assertEquals("card /storage/1A2B-3C4D/<media>", clean("card /storage/1A2B-3C4D/Music/song.mp3"))
        assertEquals("pick content://media/<redacted>", clean("pick content://media/external/images/media/42"))
    }

    @Test
    fun developerFactsStay() {
        val line = "2026-11-17 16:53:59.923 E/Armbat     tid=6445  ev.armbat.debug signal: guest killed by signal 11 " +
            "(Segmentation fault, SIG_DFL) on tid 6445, sender tid 6445, pc libmortargame.so+0x37d9f8, " +
            "frames: libc.so+0x3d521 (remove+0x18) 0x0a03ac58 version 1.8.0.1 /data/app/~~x/base.apk"
        assertEquals(line, clean(line))
    }

    @Test
    fun rawStackMemoryIsDropped() {
        val lines = listOf(
            "2026-11-17 16:12:09.232 W/Armbat     tid=5117  CombinedTP2 signal stack +000: 257478bc 257478f4 00000000",
            "guest stack +0x20: 257478bc 257478f4",
            "2026-11-17 16:12:09.232 E/Armbat     tid=5117  CombinedTP2 fault words: 257478bc: e5901000 e5812000",
            "2026-11-17 16:12:09.232 E/Armbat     tid=5117  CombinedTP2 fault data: 257478bc: 41 42 43",
            "kept",
        )
        assertEquals(listOf("kept"), CrashRedaction.lines(lines))
        assertFalse(CrashRedaction.lines(lines).any { it.contains("257478bc") })
    }
}
