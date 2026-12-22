// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ArmbatLogPropertyTest {
    private val capture = ArmbatLog::class.java.getDeclaredMethod("captureLogcat", File::class.java).apply { isAccessible = true }

    /** However many starts there were, the captures of the last few processes stay and the rest go; other files are left alone. */
    @Test
    fun oldLogcatCapturesGo() = forAll(cases = 100) { random ->
        val folder = File.createTempFile("logs", "").apply { delete(); mkdirs() }
        try {
            val own = android.os.Process.myPid()
            val ended = List(random.nextInt(40)) { 5_000_000 + it }.shuffled(random)
            ended.forEachIndexed { age, pid ->
                val time = 1_000_000_000_000 - age * 10_000L
                File(folder, "logcat-$pid.txt").apply { writeText("x"); setLastModified(time) }
                if (random.nextBoolean()) File(folder, "logcat-$pid.err").apply { writeText("x"); setLastModified(time - 5_000) }
            }
            val others = listOf("current.log", "current.4.log", "logcat-1.txt.bak", "logcat-x.txt").onEach { File(folder, it).writeText("x") }
            capture.invoke(ArmbatLog, folder)
            val left = folder.list().orEmpty().toSet()
            assertTrue("$left", left.containsAll(others))
            val kept = left.filter { it !in others }.map { it.substringAfter('-').substringBefore('.').toInt() }.toSet() - own
            assertTrue("${kept.size} captures", kept.size <= 4 + GuestSlotService.SLOTS)
            assertEquals("the newest", ended.take(kept.size).toSet(), kept)
            assertTrue("${kept.size} of ${ended.size}", kept.size == ended.size || kept.size >= 4)
        } finally {
            folder.deleteRecursively()
        }
    }
}
