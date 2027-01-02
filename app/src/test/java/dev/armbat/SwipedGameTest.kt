// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Handler
import android.os.HandlerThread
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.junit.After
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** A game that holds the main thread ends when the player swipes it away, and only then. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class SwipedGameTest {
    private val main = HandlerThread("game-main").apply { start() }
    private val release = CountDownLatch(1)
    private val ended = CountDownLatch(1)

    @Volatile
    private var inRecents = true
    private val swiped = SwipedGame(
        main.looper,
        every = 50,
        patience = 20,
        grace = 50,
        inRecents = { inRecents },
        end = ended::countDown,
    )

    @After
    fun end() {
        release.countDown()
        main.quit()
    }

    private fun hang() {
        Handler(main.looper).post { release.await(60, TimeUnit.SECONDS) }
    }

    private fun endsWithin(ms: Long) = ended.await(ms, TimeUnit.MILLISECONDS)

    @Test
    fun aHungGameEndsOnceItIsSwipedAway() {
        hang()
        swiped.watch()
        assertFalse("still in the recent apps", endsWithin(400))
        inRecents = false
        assertTrue(endsWithin(20_000))
    }

    @Test
    fun aGameThatAnswersEndsByItself() {
        // Long enough that a busy computer is not taken for a hang.
        val answering = SwipedGame(
            main.looper,
            every = 50,
            patience = 10_000,
            grace = 50,
            inRecents = { false },
            end = ended::countDown,
        )
        answering.watch()
        assertFalse(endsWithin(400))
    }

    @Test
    fun aGameThatIsOnlySlowGetsItsTime() {
        val patient = SwipedGame(
            main.looper,
            every = 50,
            patience = 20,
            grace = 60_000,
            inRecents = { false },
            end = ended::countDown,
        )
        hang()
        patient.watch()
        assertFalse(endsWithin(400))
    }
}
