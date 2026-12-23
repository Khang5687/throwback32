// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Process
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import kotlin.concurrent.thread

/**
 * Work done before anybody waits for it: on spare cores, and only while
 * [goOn] says so. Once somebody does wait ([hurry]) it is as good as theirs:
 * full priority, and nothing stops it any more.
 */
class Spare(private val goOn: () -> Boolean = { true }) {

    /** The work stopped where it was; it is done again another time. */
    class Stopped : Exception("stopped")

    private val threads = HashSet<Int>()

    @Volatile
    var hurried = false
        private set

    @Synchronized
    fun hurry() {
        hurried = true
        threads.forEach { Process.setThreadPriority(it, Process.THREAD_PRIORITY_DEFAULT) }
    }

    /** Called between two pieces of work. */
    fun check() {
        if (!hurried && !goOn()) {
            throw Stopped()
        }
    }

    /** Runs [work] at the priority this has now, and has later. */
    fun <T> run(work: () -> T): T {
        val thread = Process.myTid()
        val before = Process.getThreadPriority(thread)
        synchronized(this) {
            threads += thread
            if (!hurried) {
                Process.setThreadPriority(thread, Process.THREAD_PRIORITY_BACKGROUND)
            }
        }
        try {
            return work()
        } finally {
            synchronized(this) { threads -= thread }
            Process.setThreadPriority(thread, before)
        }
    }
}

/** Up to [lanes] threads on the pieces of one job, the caller's among them. */
class Crew(private val lanes: Int, private val spare: Spare? = null) {

    /**
     * [work] on each of [items], the answers in their order. The first failure
     * ends the rest and is thrown here, except that memory which several
     * pieces at once do not find is asked for again one by one: [work] has to
     * bear being done twice.
     */
    fun <T, R> map(items: List<T>, work: (T) -> R): List<R> = try {
        together(items, work)
    } catch (_: OutOfMemoryError) {
        Crew(1, spare).together(items, work)
    }

    private fun <T, R> together(items: List<T>, work: (T) -> R): List<R> {
        val answers = arrayOfNulls<Any?>(items.size)
        val next = AtomicInteger()
        val failure = AtomicReference<Throwable>()
        fun lane() {
            while (failure.get() == null) {
                val index = next.getAndIncrement()
                if (index >= items.size) {
                    break
                }
                try {
                    spare?.check()
                    answers[index] = work(items[index])
                } catch (error: Throwable) {
                    failure.compareAndSet(null, error)
                }
            }
        }
        val helpers = List((minOf(lanes, items.size) - 1).coerceAtLeast(0)) {
            thread(name = "armbat-crew-$it", isDaemon = true) { spare?.run(::lane) ?: lane() }
        }
        lane()
        helpers.forEach { it.join() }
        failure.get()?.let { throw it }
        @Suppress("UNCHECKED_CAST")
        return answers.asList() as List<R>
    }

    companion object {
        /**
         * As many threads as take half of the cores and half of the memory this
         * process may have, for pieces that need [bytes] each.
         */
        fun of(bytes: Long, spare: Spare?): Crew {
            val runtime = Runtime.getRuntime()
            val room = runtime.maxMemory() / 2 / bytes.coerceAtLeast(1)
            return Crew(minOf(runtime.availableProcessors() / 2L, room, 4L).toInt().coerceAtLeast(1), spare)
        }
    }
}
