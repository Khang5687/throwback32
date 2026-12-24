// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Handler
import android.os.HandlerThread
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** A main thread that stopped answering is named with its place; one that answers leaves no line. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class MainThreadCheckTest {
    private val lines = Collections.synchronizedList(ArrayList<String>())
    private val thread = HandlerThread("game-main").apply { start() }
    private val release = CountDownLatch(1)

    @After
    fun end() {
        release.countDown()
        thread.quit()
    }

    private fun run(): List<String> {
        val check = MainThreadCheck(thread.looper, before = 50, patience = 400, log = lines::add)
        check.left()
        check.left()
        Thread.getAllStackTraces().keys.filter { it.name == "tb32-main-check" }.also {
            assertEquals("one check at a time", 1, it.size)
        }.first().join(10_000)
        return lines
    }

    private fun waitsForSomebody() {
        release.await(20, TimeUnit.SECONDS)
    }

    @Test
    fun aStuckMainThreadIsNamedWithItsPlace() {
        Handler(thread.looper).post(::waitsForSomebody)
        val said = run()
        assertTrue("$said", said.first().startsWith("main thread: no answer for 400 ms"))
        assertTrue("$said", said.any { "MainThreadCheckTest.waitsForSomebody" in it })
    }

    @Test
    fun oneThatAnswersLeavesNoLine() = assertEquals(emptyList<String>(), run().toList())
}
