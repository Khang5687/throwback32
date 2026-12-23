// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.PowerManager
import android.os.SystemClock
import java.io.File
import java.io.IOException
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

/**
 * Does ahead what the first start of a game does before anything of it runs:
 * its class path ([GuestDex.prepare], most of a first start) and its unpacked
 * libraries. A game just added is prepared at once. So is, when the library is
 * opened, one whose preparing was cut short, or whose class path an update of
 * the container made out of date.
 *
 * While the library is in front, a game that was added is prepared fast
 * ([Spare.quick]): its Play button is the next one to be tapped. Everything
 * else is done on what nobody else wants.
 *
 * Nothing waits for this and nothing trusts it. A start makes what is missing
 * itself, and checks what is there as it checks the work of an earlier start.
 * When it finds its class path half made, that work is hurried and becomes the
 * start's own ([Spare]). Of the libraries it waits for those that are being
 * unpacked at that moment, and unpacks the rest itself.
 *
 * What is still to do is a file per game in `files/first`, so a process that
 * ends in the middle leaves work for the next one and nothing else.
 */
internal class FirstStart(private val context: Context, private val phone: Phone = Phone(context)) {

    /** What the work needs from outside; a test has its own. */
    open class Phone(private val context: Context) {

        /** Why the work has to wait now, or null. */
        open fun hindrance(): String? {
            val power = context.getSystemService(PowerManager::class.java)
            val battery = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            return when {
                battery?.getBooleanExtra(BatteryManager.EXTRA_BATTERY_LOW, false) == true -> "battery low"
                power.isPowerSaveMode -> "battery saver on"
                power.currentThermalStatus >= PowerManager.THERMAL_STATUS_MODERATE -> "phone hot"
                room() < ROOM -> "storage low"
                else -> null
            }
        }

        open fun room(): Long = context.filesDir.usableSpace

        /** Unpacks library [index] of [app] into [folder] unless it is there; false when there are no more than that. */
        open fun library(app: ApkInfo, folder: File, index: Int): Boolean =
            when (GuestNatives.prepareLibrary(app.path, ApkSplits.paths(app.path).toTypedArray(), folder.path, index)) {
                1 -> true
                0 -> false
                else -> throw IOException("a library of ${app.packageName} cannot be unpacked")
            }

        /** How long to wait before asking [hindrance] again, and before the library's opening starts work. */
        open val patience: Long get() = 15_000
        open val grace: Long get() = 4_000

        /** How often a phone that was fine is asked again while the work goes on. */
        open val pace: Long get() = 1_000

        internal companion object {
            /** Kept free: a class path and its libraries take a few hundred MB at most. */
            const val ROOM = 1L shl 30
        }
    }

    private class Job(val app: ApkInfo, val libraries: Boolean)

    private val lock = Object()

    /** By package, the game added last at the end. */
    private val jobs = LinkedHashMap<String, Job>()
    private var worker: Thread? = null
    private var playing: String? = null
    private var current: Pair<Job, Spare>? = null
    private var inFront = false

    /** The archives this process asked [GuestDex.isOutdated] about. */
    private val looked = HashSet<String>()

    private val notes = File(context.filesDir, "first")

    /** Where the runtime looks for a game's libraries (GuestContainer::LoadApk). */
    private val libraries = File(context.codeCacheDir, "armbat/app-libs-ahead")

    /** [app] was put into the library, maybe in the place of an older version, whose archives were [before]. */
    fun added(app: ApkInfo, before: List<String> = emptyList()) {
        forget(app.packageName, before.filter { it != app.path })
        note(app.packageName, WITH_LIBRARIES)
        add(Job(app, true), 0)
    }

    /** Goes on with what an earlier process did not finish, for the games [apps] of the library. */
    fun resume(apps: List<ApkInfo>) {
        val byName = apps.associateBy { it.packageName }
        val left = notes.listFiles().orEmpty().sortedBy { it.lastModified() }
        for (note in left) {
            val app = byName[note.name]
            if (app == null) {
                forget(note.name, emptyList())
            } else if (synchronized(lock) { jobs[note.name]?.app?.path != app.path }) {
                add(Job(app, runCatching { note.readText() }.getOrNull() == WITH_LIBRARIES), phone.grace)
            }
        }
        for (app in apps) {
            if (synchronized(lock) { looked.add(app.path) } && !File(notes, app.packageName).exists() &&
                GuestDex.isOutdated(context, app.path, app.packageName)
            ) {
                note(app.packageName, "")
                add(Job(app, false), phone.grace)
            }
        }
        // Of games taken away behind the container's back.
        for (folder in libraries.listFiles().orEmpty()) {
            if (folder.name.removeSuffix(STAMPS) !in byName) {
                folder.deleteRecursively()
            }
        }
    }

    /** The library came to the front ([shown]) or left it. */
    fun libraryInFront(shown: Boolean) = synchronized(lock) {
        inFront = shown
        current?.let { (job, spare) -> spare.quick = shown && job.libraries }
    }

    /** A game starts. Its own preparing now serves the start, any other's makes room. */
    fun starting(packageName: String) = synchronized(lock) {
        playing = packageName
        current?.let { (job, spare) -> if (job.app.packageName == packageName) spare.hurry() }
        jobs.remove(packageName)
        File(notes, packageName).delete()
        lock.notifyAll()
    }

    /** The start came to nothing: the library is in front again. */
    fun failed() = synchronized(lock) {
        playing = null
        if (jobs.isNotEmpty()) {
            begin(phone.grace)
        }
    }

    /** Takes away what was prepared for a game that is gone, or was at [paths] before an update. */
    fun forget(packageName: String, paths: List<String>) {
        synchronized(lock) {
            jobs.remove(packageName)
            File(notes, packageName).delete()
            // The work ends at its next step.
            while (current?.first?.app?.packageName == packageName && worker != Thread.currentThread()) {
                lock.wait()
            }
        }
        deleteLibraries(packageName)
        // A game that runs has its class path open.
        if (paths.isNotEmpty() && synchronized(lock) { playing != packageName }) {
            GuestDex.forget(context, packageName, paths)
        }
    }

    private fun note(packageName: String, text: String) {
        notes.mkdirs()
        runCatching { File(notes, packageName).writeText(text) }
    }

    private fun deleteLibraries(packageName: String) {
        File(libraries, packageName).deleteRecursively()
        File(libraries, packageName + STAMPS).deleteRecursively()
    }

    private fun add(job: Job, grace: Long) = synchronized(lock) {
        jobs.remove(job.app.packageName)
        jobs[job.app.packageName] = job
        begin(grace)
        lock.notifyAll()
    }

    private fun begin(grace: Long) {
        if (worker == null && playing == null) {
            worker = thread(name = "armbat-first-start", isDaemon = true) { work(SystemClock.elapsedRealtime() + grace) }
        }
    }

    private fun work(from: Long) {
        rest(from - SystemClock.elapsedRealtime())
        while (true) {
            val why = phone.hindrance()
            if (why != null) {
                if (why != told) {
                    ArmbatLog.i(TAG, "first start: waiting, $why")
                }
                told = why
                rest(phone.patience)
            }
            val (job, spare) = synchronized(lock) {
                val next = jobs.values.lastOrNull()
                if (next == null || playing != null) {
                    worker = null
                    return
                }
                val spare = Spare { mayGoOn(next) }.apply { quick = inFront && next.libraries }
                (next to spare).takeIf { why == null }?.also { current = it }
            } ?: continue
            told = null
            var done = true
            try {
                spare.run { prepare(job, spare) }
            } catch (_: Spare.Stopped) {
                ArmbatLog.i(TAG, "first start: ${job.app.packageName} stopped, ${reason(job) ?: told}")
                done = false
            } catch (error: Throwable) {
                // The start meets the same, and tells the player.
                ArmbatLog.w(TAG, "first start: ${job.app.packageName} not prepared: $error")
            }
            synchronized(lock) {
                current = null
                if (done && jobs[job.app.packageName] === job) {
                    jobs.remove(job.app.packageName)
                    // The libraries of a game that is still being copied come after the copy (resume).
                    if (!job.libraries || job.app.note == null) {
                        File(notes, job.app.packageName).delete()
                    }
                }
                lock.notifyAll()
            }
        }
    }

    /** Waits, unless a game starts or one is added. */
    private fun rest(time: Long) = synchronized(lock) {
        if (time > 0 && playing == null) {
            lock.wait(time)
        }
    }

    private fun prepare(job: Job, spare: Spare) {
        val app = job.app
        val started = SystemClock.elapsedRealtime()
        GuestDex.prepare(
            context,
            app.path,
            app.packageName,
            GuestStorage.dataDir(app.packageName),
            GuestStorage.obbDir(app.packageName),
            withoutCode = true,
            spare = spare,
        )
        val ready = SystemClock.elapsedRealtime()
        ArmbatLog.i(TAG, "first start: ${app.packageName} class path ready in ${ready - started} ms")
        if (!job.libraries || app.note != null) {
            return
        }
        val folder = File(libraries, app.packageName)
        // One that a process left half written.
        folder.listFiles { file -> ".tmp-" in file.name }?.forEach { it.delete() }
        val count = unpack(app, folder, spare) ?: return
        ArmbatLog.i(TAG, "first start: ${app.packageName} $count libraries ready in ${SystemClock.elapsedRealtime() - ready} ms")
    }

    /** All libraries of [app], on several threads while the work is quick; how many, or null when a start does the rest. */
    private fun unpack(app: ApkInfo, folder: File, spare: Spare): Int? {
        val next = AtomicInteger()
        val count = AtomicInteger()
        while (!spare.hurried) {
            val lanes = if (spare.quick) LANES else 1
            val ended = Crew(lanes, spare).map(List(lanes) { it }) {
                // Quick no longer, or again: with as many threads as that takes.
                while (!spare.hurried && spare.quick == (lanes > 1)) {
                    spare.check()
                    if (!phone.library(app, folder, next.getAndIncrement())) {
                        return@map true
                    }
                    count.incrementAndGet()
                }
                false
            }
            if (ended.any { it }) {
                return count.get()
            }
        }
        return null
    }

    /** What [hindrance] said last, and when. */
    @Volatile
    private var told: String? = null

    @Volatile
    private var asked = 0L

    /** Asked before each dex, and each step on one. */
    private fun mayGoOn(job: Job): Boolean {
        if (reason(job) != null) {
            return false
        }
        val now = SystemClock.elapsedRealtime()
        if (now - asked >= phone.pace) {
            asked = now
            told = phone.hindrance()
        }
        return told == null
    }

    private fun reason(job: Job): String? = synchronized(lock) {
        when {
            playing != null -> "$playing starts"
            jobs[job.app.packageName] !== job -> "it was removed or replaced"
            else -> null
        }
    }

    companion object {
        private const val TAG = "Armbat"
        private const val WITH_LIBRARIES = "libraries"
        private const val STAMPS = ".stamps"

        /** Threads that unpack while the work is quick. Each has a whole library in memory. */
        private const val LANES = 4

        @Volatile
        private var shared: FirstStart? = null

        /** The one of this process. */
        fun of(context: Context): FirstStart = shared ?: synchronized(this) {
            shared ?: FirstStart(context.applicationContext ?: context).also { shared = it }
        }
    }
}
