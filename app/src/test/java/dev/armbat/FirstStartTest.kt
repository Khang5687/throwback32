// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.pm.PackageManager
import android.os.BatteryManager
import android.os.PowerManager
import android.os.Process
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread
import kotlin.random.Random
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment

/** What is made ready before a game's first start, and what may stop it, take it over or undo it. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class FirstStartTest {
    private val app = RuntimeEnvironment.getApplication()
    private val home = File(app.cacheDir, "first-${System.nanoTime()}").apply { mkdirs() }
    private val guest = MadeGuest(app, home, Random(1))
    private val opened = CopyOnWriteArrayList<FirstStart>()

    /** A place in the work where it waits until the test has done its part. */
    private class Gate {
        private val arrived = CountDownLatch(1)
        private val go = CountDownLatch(1)

        fun pass() {
            arrived.countDown()
            go.await(20, TimeUnit.SECONDS)
        }

        fun awaitWork() = assertTrue("the work does not get there", arrived.await(20, TimeUnit.SECONDS))
        fun open() = go.countDown()
    }

    /** Before the rewrite: the dex files are out, and each of them is still a step to come. */
    @Volatile private var inClassPath: Gate? = null

    /** Between the first library and the second. */
    @Volatile private var inLibraries: Gate? = null

    /** Which threads began a rewrite. */
    private val rewriters = CopyOnWriteArrayList<String>()

    private val context = object : ContextWrapper(guest) {
        override fun getApplicationContext(): Context = this
        override fun getPackageManager(): PackageManager {
            // The store asks for other installs before it lets anybody rewrite.
            if (Throwable().stackTrace.any { it.className.contains("GuestDexStore") && it.methodName == "peers" }) {
                rewriters += Thread.currentThread().name
                inClassPath?.pass()
            }
            return super.getPackageManager()
        }
    }

    private val phone = object : FirstStart.Phone(context) {
        @Volatile var problem: String? = null
        @Volatile var asked = 0

        override val patience = 20L
        override val grace = 0L
        override val pace = 0L

        override fun hindrance(): String? = problem.also { asked++ }

        override fun library(app: ApkInfo, folder: File): Boolean {
            val index = folder.list().orEmpty().size
            if (index == 1) inLibraries?.pass()
            if (index == LIBRARIES) return false
            folder.mkdirs()
            File(folder, "lib$index.so").writeText(app.path)
            return true
        }
    }

    @Before
    fun storage() = ShadowEnvironment.setExternalStorageDirectory(File(home, "shared").apply { mkdirs() }.toPath())

    @After
    fun end() {
        inClassPath?.open()
        inLibraries?.open()
        opened.forEach { it.starting("nobody") }
        awaitEnd()
        home.deleteRecursively()
    }

    /** The preparing of one process of the container. */
    private fun process() = FirstStart(context, phone).also { opened += it }

    private fun game(name: String, version: Int = 1): ApkInfo {
        val made = MadeDex(Random(version))
        val files = List(3) { index ->
            val dex = if (index == 0) "classes.dex" else "classes${index + 1}.dex"
            dex to made.write(File(home, "made-$name-$version-$index.dex"), listOf(made.type("Lcom/g/T$index;", 6, found = true)))
        }
        val archive = guest.archive("$name-$version.apk", files)
        return ApkInfo(archive.path, name, name, "$version", 1, emptyList(), emptyList(), null)
    }

    private fun await(what: String, condition: () -> Boolean) {
        val end = System.nanoTime() + 20_000_000_000
        while (!condition()) {
            assertTrue("$what: not within 20 s", System.nanoTime() < end)
            Thread.sleep(5)
        }
    }

    private fun awaitEnd() = await("the work ends") { Thread.getAllStackTraces().keys.none { it.name == "armbat-first-start" } }

    private fun notes() = File(guest.filesDir, "first").list().orEmpty().sorted()
    private fun classPaths(app: ApkInfo, files: File = guest.filesDir) = File(files, "dex/${File(app.path).nameWithoutExtension}")
        .listFiles().orEmpty().filter { File(it, ".ok").isFile }

    /** What is in the making: folders that become whole by getting their name. */
    private fun halves(files: File = guest.filesDir) =
        files.walk().filter { it.isDirectory && (it.name.startsWith(".tmp-") || it.name.startsWith(".new-")) }.toList()
    private fun rewrites(app: ApkInfo) = File(guest.filesDir, "dexstore").list().orEmpty().filter { it.startsWith(app.packageName + "-") }
    private fun libraries(app: ApkInfo) =
        File(guest.codeCacheDir, "armbat/app-libs-ahead/${app.packageName}").listFiles().orEmpty().map { it.readText() }

    /** What a start does for the class path. */
    private fun start(app: ApkInfo): File = GuestDex.prepare(
        context, app.path, app.packageName, GuestStorage.dataDir(app.packageName), GuestStorage.obbDir(app.packageName),
    ).last().parentFile!!

    @Test
    fun anAddedGameIsReadyAndItsStartTakesThat() {
        val game = game("com.a")
        val preparing = process()
        preparing.added(game)
        await("prepared") { notes().isEmpty() }
        val ready = classPaths(game).single()
        // The container is opened again before the game is.
        val later = process()
        later.resume(listOf(game))
        awaitEnd()
        assertEquals(LIBRARIES, libraries(game).size)
        later.starting(game.packageName)
        assertEquals(ready, start(game))
        assertEquals("the start rewrote nothing", listOf("armbat-first-start"), rewriters.toList())
    }

    /** An update of the container rewrites otherwise: the class path of every game that has one is made again. */
    @Test
    fun aClassPathOfAnOlderContainerIsMadeAgain() {
        val game = game("com.a")
        val untouched = game("com.b")
        val now = start(game)
        val old = File(now.parentFile, "0".repeat(16))
        assertTrue(now.renameTo(old))
        process().resume(listOf(game, untouched))
        await("made again") { classPaths(game).map { it.name } == listOf(now.name) }
        awaitEnd()
        assertEquals("nobody started or added it", emptyList<File>(), classPaths(untouched))
        assertEquals("a game that was started has its libraries", emptyList<String>(), libraries(game))
    }

    /** The start gets the class path that is half made, though the phone is hot by then, and rewrites nothing itself. */
    @Test
    fun aStartTakesOverWhatIsHalfMade() {
        for (told in listOf(true, false)) {
            val game = game(if (told) "com.told" else "com.untold")
            val gate = Gate().also { inClassPath = it }
            rewriters.clear()
            val preparing = process()
            preparing.added(game)
            gate.awaitWork()
            // A guest's service slot starts without telling the preparing.
            phone.problem = "phone hot"
            if (told) {
                preparing.starting(game.packageName)
                // It goes on at once: the game's process needs a while to come up.
                gate.open()
                await("the class path") { classPaths(game).size == 1 }
                assertEquals(classPaths(game).single(), start(game))
            } else {
                var served: File? = null
                val start = thread(name = "start") { served = start(game) }
                await("the start waits for the class path") { start.state == Thread.State.BLOCKED }
                gate.open()
                start.join(20_000)
                assertEquals(classPaths(game).single(), served)
            }
            assertEquals("told $told", listOf("armbat-first-start"), rewriters.toList())
            phone.problem = null
            preparing.starting("nobody")
            awaitEnd()
        }
    }

    /** A start waits for no library: it unpacks what is missing itself. */
    @Test
    fun aStartEndsTheUnpackingOfItsLibraries() {
        val game = game("com.a")
        val gate = Gate().also { inLibraries = it }
        val preparing = process()
        preparing.added(game)
        gate.awaitWork()
        preparing.starting(game.packageName)
        start(game)
        gate.open()
        awaitEnd()
        assertEquals("the one that was on its way", 2, libraries(game).size)
        assertEquals(emptyList<String>(), notes())
    }

    @Test
    fun anotherGamesStartStopsItAndTheNextProcessGoesOn() {
        for (early in listOf(true, false)) {
            val game = game(if (early) "com.a" else "com.b")
            val gate = Gate()
            if (early) inClassPath = gate else inLibraries = gate
            val preparing = process()
            preparing.added(game)
            gate.awaitWork()
            preparing.starting("com.other")
            gate.open()
            awaitEnd()
            assertTrue("it went on beside the other game", libraries(game).size < LIBRARIES)
            assertEquals(emptyList<File>(), halves())
            assertEquals("still to do", listOf(game.packageName), notes())
            inClassPath = null
            process().resume(listOf(game))
            await("prepared") { notes().isEmpty() }
            assertEquals(LIBRARIES, libraries(game).size)
            assertEquals(1, classPaths(game).size)
        }
    }

    @Test
    fun itWaitsForThePhoneAndGoesOnLater() {
        val game = game("com.a")
        phone.problem = "battery low"
        process().added(game)
        await("the phone is asked again") { phone.asked > 5 }
        assertEquals("nothing done", emptyList<String>(), rewriters.toList())
        val gate = Gate().also { inClassPath = it }
        phone.problem = null
        gate.awaitWork()
        phone.problem = "phone hot"
        val asked = phone.asked
        gate.open()
        await("the phone is asked again") { phone.asked > asked + 5 }
        assertEquals("it went on", emptyList<File>(), classPaths(game))
        assertEquals(emptyList<File>(), halves())
        inClassPath = null
        phone.problem = null
        await("prepared") { notes().isEmpty() }
        assertEquals(1, classPaths(game).size)
        assertEquals(LIBRARIES, libraries(game).size)
    }

    @Test
    fun aLowBatteryAHotPhoneAndAFullStorageAreReasonsToWait() {
        val power = shadowOf(app.getSystemService(PowerManager::class.java))
        var room = Long.MAX_VALUE
        val real = object : FirstStart.Phone(app) {
            override fun room() = room
        }
        fun battery(low: Boolean) {
            @Suppress("DEPRECATION")
            app.sendStickyBroadcast(Intent(Intent.ACTION_BATTERY_CHANGED).putExtra(BatteryManager.EXTRA_BATTERY_LOW, low))
        }
        assertNull(real.hindrance())
        battery(true)
        assertEquals("battery low", real.hindrance())
        battery(false)
        assertNull(real.hindrance())
        power.setIsPowerSaveMode(true)
        assertEquals("battery saver on", real.hindrance())
        power.setIsPowerSaveMode(false)
        power.setCurrentThermalStatus(PowerManager.THERMAL_STATUS_MODERATE)
        assertEquals("phone hot", real.hindrance())
        power.setCurrentThermalStatus(PowerManager.THERMAL_STATUS_LIGHT)
        assertNull(real.hindrance())
        room = 1000
        assertEquals("storage low", real.hindrance())
    }

    /** The disk as a process leaves it that ends right there: the next one finishes, and keeps nothing of the halves. */
    @Test
    fun aProcessThatEndsLeavesNothingBrokenAndNothingOver() {
        for (early in listOf(true, false)) {
            val game = game(if (early) "com.a" else "com.b")
            val gate = Gate()
            if (early) inClassPath = gate else inLibraries = gate
            process().added(game)
            gate.awaitWork()
            val dead = File(home, "dead").apply { deleteRecursively() }
            File(home, "files").copyRecursively(File(dead, "files"))
            File(home, "code").copyRecursively(File(dead, "code"))
            opened.last().starting("nobody")
            gate.open()
            awaitEnd()
            inClassPath = null
            for (part in listOf("files", "code")) {
                File(home, part).deleteRecursively()
                File(dead, part).copyRecursively(File(home, part))
            }
            // No process has this id.
            halves().sortedByDescending { it.path.length }.forEach {
                it.renameTo(File(it.parentFile, it.name.replace("-${Process.myPid()}", "-999999999")))
            }
            assertTrue(!early || halves().isNotEmpty())
            process().resume(listOf(game))
            await("prepared") { notes().isEmpty() }
            assertEquals(1, classPaths(game).size)
            assertEquals(List(LIBRARIES) { game.path }, libraries(game))
            assertEquals(emptyList<File>(), halves())
        }
    }

    @Test
    fun anUpdateOrARemovalDropsWhatWasPrepared() {
        val old = game("com.a", 1)
        val new = game("com.a", 2)
        val preparing = process()
        preparing.added(old)
        await("prepared") { notes().isEmpty() }
        val before = rewrites(old).single()
        preparing.added(new, listOf(old.path))
        await("prepared") { notes().isEmpty() }
        assertEquals(emptyList<File>(), classPaths(old))
        assertEquals(1, classPaths(new).size)
        assertTrue(rewrites(new).single() != before)
        assertEquals(List(LIBRARIES) { new.path }, libraries(new))

        // Removed while it is being prepared.
        val gate = Gate().also { inLibraries = it }
        val other = game("com.b")
        preparing.added(other)
        gate.awaitWork()
        val removal = thread { preparing.forget(other.packageName, listOf(other.path)) }
        await("the removal waits for the step to end") { removal.state == Thread.State.WAITING }
        gate.open()
        removal.join(20_000)
        preparing.forget(new.packageName, listOf(new.path))
        for (gone in listOf(new, other)) {
            assertEquals(emptyList<File>(), classPaths(gone))
            assertEquals(emptyList<String>(), rewrites(gone))
            assertEquals(emptyList<String>(), libraries(gone))
        }
        assertEquals(emptyList<String>(), notes())
    }

    private companion object {
        const val LIBRARIES = 3
    }
}
