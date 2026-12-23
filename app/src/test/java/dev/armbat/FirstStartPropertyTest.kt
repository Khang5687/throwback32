// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.ContextWrapper
import android.content.pm.PackageManager
import java.io.File
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import kotlin.concurrent.thread
import kotlin.random.Random
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment

/**
 * A game that was added is prepared on several threads, and at any step of that
 * the player may tap Play on it or on another game, leave the app or come back,
 * and the phone may get hot. Whatever happens when: nothing is made twice, a
 * start gets a whole class path, and what was cut short is finished later.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class FirstStartPropertyTest {
    private val app = RuntimeEnvironment.getApplication()

    private enum class End { NOTHING, PLAY, PLAY_ANOTHER }

    /** One game that is added, and what happens at which step of its preparing. */
    private inner class Case(random: Random, private val home: File) {
        private val guest = MadeGuest(app, home, random)
        private val libraryCount = random.nextInt(12)
        private val seed = random.nextInt()

        private val happens = HashMap<Int, () -> Unit>()
        private val end = End.values().random(random)
        private val wasInFront = random.nextBoolean()
        private val leaves = random.nextBoolean()
        private val steps = AtomicInteger()

        /** Asks for the phone's state that are still answered with a reason to wait. */
        private val hot = AtomicInteger()
        private val everHot = AtomicBoolean()

        private val rewrites = AtomicInteger()
        private val making = ConcurrentHashMap.newKeySet<Int>()
        private val atOnce = AtomicInteger()
        private val afterPlay = AtomicInteger()
        private val played = AtomicBoolean()
        private val wrong = AtomicReference<String>()
        private var start: Thread? = null
        private val served = AtomicReference<Result<List<File>>>()

        private val context = object : ContextWrapper(guest) {
            override fun getApplicationContext(): Context = this
            override fun getPackageManager(): PackageManager {
                // The store asks for other installs before it lets anybody rewrite.
                if (Throwable().stackTrace.any { it.className.contains("GuestDexStore") && it.methodName == "peers" }) {
                    rewrites.incrementAndGet()
                }
                return super.getPackageManager()
            }
        }

        private val phone = object : FirstStart.Phone(context) {
            override val patience = 1L
            override val grace = 0L
            override val pace = 0L

            /** Asked before every piece of work, on the thread that is about to do it. */
            override fun hindrance(): String? {
                happens[steps.getAndIncrement()]?.invoke()
                return if (hot.getAndUpdate { maxOf(it - 1, 0) } > 0) "phone hot" else null
            }

            /** What GuestApk::PrepareNativeLibrary does. */
            override fun library(app: ApkInfo, folder: File, index: Int): Boolean {
                if (index >= libraryCount) return false
                val target = File(folder, "lib$index.so")
                if (target.isFile) return true
                if (!making.add(index)) wrong.set("library $index is made twice")
                if (played.get()) afterPlay.incrementAndGet()
                val now = atOnce.incrementAndGet()
                if (now > (if (wasInFront || leaves) LANES else 1)) wrong.set("$now libraries at once")
                folder.mkdirs()
                File(folder, "lib$index.so.tmp-1").apply { writeText(app.path) }.renameTo(target)
                atOnce.decrementAndGet()
                return true
            }
        }

        private val preparing = FirstStart(context, phone)
        private val game = run {
            val dexes = List(1 + random.nextInt(4)) { index ->
                val made = MadeDex(Random(seed + index))
                val name = if (index == 0) "classes.dex" else "classes${index + 1}.dex"
                name to made.write(File(home, name), listOf(made.type("Lcom/g/T$index;", 4, found = random.nextBoolean())))
            }
            ApkInfo(guest.archive("game", dexes).path, "com.a", "com.a", "1", 1, emptyList(), emptyList(), null)
        }

        init {
            // About as many steps as the whole work has.
            fun step() = random.nextInt(3 * 4 + libraryCount + 2)
            if (leaves) {
                repeat(1 + random.nextInt(4)) { turn -> happens[step()] = { preparing.libraryInFront((turn % 2 == 0) != wasInFront) } }
            }
            repeat(random.nextInt(3)) {
                val asks = 1 + random.nextInt(5)
                happens[step()] = {
                    everHot.set(true)
                    hot.set(asks)
                }
            }
            if (end != End.NOTHING) {
                happens[step()] = ::play
            }
        }

        private fun prepare() = GuestDex.prepare(
            context, game.path, game.packageName, GuestStorage.dataDir(game.packageName), GuestStorage.obbDir(game.packageName),
        )

        private fun play() {
            if (end == End.PLAY_ANOTHER) {
                preparing.starting("com.other")
                return
            }
            preparing.starting(game.packageName)
            played.set(true)
            start = thread { served.set(runCatching { prepare() }) }
        }

        private fun rest() {
            val limit = System.nanoTime() + 20_000_000_000
            while (Thread.getAllStackTraces().keys.any { it.name == "armbat-first-start" }) {
                check(System.nanoTime() < limit) { "the work does not end" }
                Thread.sleep(1)
            }
        }

        private fun notes() = File(guest.filesDir, "first").list().orEmpty().toList()

        fun run() {
            preparing.libraryInFront(wasInFront)
            preparing.added(game)
            rest()
            start?.join(20_000)
            if (start != null) {
                val classPath = served.get()?.getOrThrow() ?: error("the start gets no class path")
                check(classPath.all { it.isFile } && File(classPath.last().parentFile, ".ok").isFile) { "the start gets half a class path" }
                // Each thread may just have asked when Play was tapped.
                check(afterPlay.get() <= LANES) { "${afterPlay.get()} libraries begun after Play" }
            }
            if (!everHot.get()) {
                check(rewrites.get() <= 1) { "${rewrites.get()} rewrites" }
            }
            if (start == null && notes().isNotEmpty()) {
                // The next time the app is opened, with nothing in the way.
                check(end == End.PLAY_ANOTHER) { "it gave up" }
                happens.clear()
                hot.set(0)
                FirstStart(context, phone).resume(listOf(game))
                rest()
            }
            wrong.get()?.let { error(it) }
            check(notes().isEmpty()) { "still to do: ${notes()}" }
            val made = File(guest.codeCacheDir, "armbat/app-libs-ahead/com.a").listFiles().orEmpty()
            check(made.none { ".tmp-" in it.name }) { "half a library" }
            if (start == null) {
                check(made.size == libraryCount) { "${made.size} of $libraryCount libraries" }
            }
            val halves = guest.filesDir.walk().filter { it.isDirectory && (it.name.startsWith(".tmp-") || it.name.startsWith(".new-")) }
            check(halves.none()) { "left over: ${halves.toList()}" }
            val before = rewrites.get()
            prepare()
            check(rewrites.get() == before) { "the next start rewrites again" }
        }
    }

    @Test
    fun aGameIsPreparedOnceWhateverHappensMeanwhile() = forAll(150) { random ->
        val home = File(app.cacheDir, "first-start-${System.nanoTime()}").apply { mkdirs() }
        try {
            Case(random, home).apply {
                ShadowEnvironment.setExternalStorageDirectory(File(home, "shared").apply { mkdirs() }.toPath())
                run()
            }
        } finally {
            home.deleteRecursively()
        }
    }

    private companion object {
        const val LANES = 4
    }
}
