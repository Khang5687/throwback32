// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Handler
import android.os.Looper
import android.os.MessageQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * After the player left a game: does the main thread still answer? When it does
 * not, the platform cannot bring the game back, and the player returns to a
 * black screen with nothing in the log (The Blockheads). Then the log says
 * where that thread is, and where the threads are that wait for a lock.
 *
 * [log] takes one line at a time.
 */
internal class MainThreadCheck(
    private val looper: Looper = Looper.getMainLooper(),
    /** The time the game's own pause and stop get first. */
    private val before: Long = 3000,
    private val patience: Long = 4000,
    private val log: (String) -> Unit,
) {
    private var running: Thread? = null

    /** The game left the screen. At most one check at a time. Main thread only. */
    fun left() {
        if (running?.isAlive == true) {
            return
        }
        running = Thread(::check, "tb32-main-check").apply { isDaemon = true }.also(Thread::start)
    }

    private fun check() {
        Thread.sleep(before)
        val answered = CountDownLatch(1)
        // An ordinary message, as the platform's own are: a queue that a lost
        // barrier holds back does not deliver it either.
        Handler(looper).post(answered::countDown)
        if (answered.await(patience, TimeUnit.MILLISECONDS)) {
            return
        }
        val main = looper.thread
        val frames = main.stackTrace
        // Waiting for a message with one in the queue: a barrier is in front.
        val idle = frames.any { it.className == MessageQueue::class.java.name && it.methodName.startsWith("next") }
        log(
            "main thread: no answer for $patience ms after the game left the screen, ${main.state}" +
                if (idle) ", waits for messages while one waits for it (a barrier was left in its queue)" else "",
        )
        frames.take(FRAMES).forEach { log("main thread:   at $it") }
        Thread.getAllStackTraces()
            .filter { (thread, _) -> thread !== main && thread.state == Thread.State.BLOCKED }
            .forEach { (thread, stack) ->
                log("main thread: ${thread.name} waits for a lock")
                stack.take(FRAMES).forEach { log("main thread:   at $it") }
            }
    }

    private companion object {
        const val FRAMES = 30
    }
}
