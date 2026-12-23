// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import dalvik.system.DexFile
import java.io.ByteArrayOutputStream
import java.io.DataOutputStream
import java.io.File
import java.nio.ByteBuffer
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.annotation.RealObject

/**
 * How a guest's Java code is loaded: which files its loaders get for the ones it names (GuestDexRuntime), what its class
 * path becomes when it adds to it (GuestDexElements), what a DexFile of its own answers (GuestDexFiles), and from which
 * of four places a class comes (GuestLauncher.GuestClassLoader).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31], shadows = [GuestDexLoadPropertyTest.FakeDexFile::class])
class GuestDexLoadPropertyTest {
    private val context = RuntimeEnvironment.getApplication()

    // 4759d9e (Android 14 refuses a dex that can be written), f392114 (run-time dex is rewritten too).
    @Test
    fun aGuestsClassPathIsStagedInOrder() = forAll(70) { random -> stage(random, twice = false, NAMES) }

    // What a game calls its download is up to the game, and no reason to leave its code as it is.
    @Test
    fun aDexWithAnOddNameIsRewrittenToo() = forAll(40) { random -> stage(random, twice = false, ODD_NAMES) }

    // A jar with several dex files is one entry: the first of them that has a class gives it.
    @Test
    fun aClassInTwoDexFilesOfAJarComesFromTheFirst() = forAll(40) { random -> stage(random, twice = true, NAMES) }

    private fun stage(random: Random, twice: Boolean, ends: List<String>) = inFolder(context, "stage") { home ->
        val guest = MadeGuest(context, home, random)
        GuestDexRuntime.initialize(guest)
        GuestDex.attachDynamic(guest, MadeDex.GUEST, guest.data, guest.obb)
        val made = MadeDex(random)
        var classes = 0
        fun dex(name: String): File = made.write(
            File(home, name),
            listOfNotNull(
                made.type("Lcom/example/D0C${classes++};", random.nextInt(3), found = true),
                if (twice) made.type("Lcom/example/Twice;", 1, found = true) else null,
            ),
        )
        val sources = ArrayList<File>()
        val originals = LinkedHashMap<File, ByteArray?>()
        val entries = List(1 + random.nextInt(3)) { index ->
            val name = "$index" + ends.random(random)
            when (if (twice) 1 else random.nextInt(6)) {
                0 -> File(home, name).also { originals[it] = null }
                1, 2 -> {
                    val inside = List(1 + random.nextInt(3)) { (if (it == 0) "classes.dex" else "classes${it + 1}.dex") to dex("in-$index-$it.dex") }
                    sources += inside.map { it.second }
                    guest.archive("jar$index", inside.shuffled(random) + ("notes.txt" to File(home, "notes").apply { writeText("x") }))
                        .renameTo(File(home, name))
                    File(home, name).also { originals[it] = it.readBytes() }
                }
                3 -> File(home, name).apply { writeText(random.text(30)) }.also { originals[it] = it.readBytes() }
                else -> dex(name).also {
                    sources += it
                    originals[it] = it.readBytes()
                }
            }
        }
        val path = GuestDexRuntime.stageDexPath(entries.joinToString(":") { it.path }).split(':').map(::File)
        val unpacked = path.flatMap { file ->
            val magic = if (file.isFile) file.inputStream().use { it.readNBytes(4) } else ByteArray(0)
            when {
                magic.contentEquals("dex\n".toByteArray()) -> listOf(file)
                magic.contentEquals("PK\u0003\u0004".toByteArray()) -> java.util.zip.ZipFile(file).use { zip ->
                    (1..4).mapNotNull { zip.getEntry(if (it == 1) "classes.dex" else "classes$it.dex") }.map { entry ->
                        File(home, "un-${file.name.take(20)}-${entry.name}").apply {
                            delete()
                            writeBytes(zip.getInputStream(entry).readBytes())
                            setReadOnly()
                        }
                    }
                }
                else -> emptyList()
            }
        }
        // Loaded alone, each run-time dex knows only its own classes' parents.
        if (sources.isNotEmpty()) checkServedAlone(guest, unpacked, sources)
        // Each entry is still on the path, in order, as a copy nobody can write to; the guest's own file is untouched.
        val copies = path.filter { !it.name.startsWith("patch-") }.toMutableList()
        for ((file, bytes) in originals) {
            if (bytes == null) {
                assertTrue("$file in $path", copies.remove(file))
                continue
            }
            assertTrue("$file", file.canWrite())
            assertArrayEquals(bytes, file.readBytes())
            val copy = copies.firstOrNull { it.isFile && it.readBytes().contentEquals(bytes) } ?: throw AssertionError("$file not in $path")
            assertTrue("$copy", java.nio.file.Files.getPosixFilePermissions(copy.toPath()).none { it.name.endsWith("WRITE") })
            assertTrue("$copy is the guest's own", copy.path != file.path)
        }
    }

    private fun checkServedAlone(guest: MadeGuest, loaded: List<File>, sources: List<File>) {
        val seen = HashSet<String>()
        for (source in sources) {
            // A class of an earlier file hides this one's.
            val names = MadeDex.classes(source).map { it.type }.filter(seen::add).toSet()
            checkServed(guest, loaded, listOf(source), listOf(source), only = names)
        }
    }

    // f392114: the buffers' own bytes, from where the guest left them, and the guest finds them there again.
    @Test
    fun buffersAreStagedFromTheirPosition() = forAll(50) { random ->
        inFolder(context, "buffers") { home ->
            val guest = MadeGuest(context, home, random)
            GuestDexRuntime.initialize(guest)
            GuestDex.attachDynamic(guest, MadeDex.GUEST, guest.data, guest.obb)
            val made = MadeDex(random)
            val sources = List(1 + random.nextInt(3)) { made.write(File(home, "$it.dex"), listOf(made.type("Lcom/example/B$it;", random.nextInt(3), found = true))) }
            val buffers = sources.map { source ->
                val before = random.nextInt(20)
                val bytes = source.readBytes()
                val whole = if (random.nextBoolean()) ByteBuffer.allocateDirect(bytes.size + before + 9) else ByteBuffer.allocate(bytes.size + before + 9)
                whole.position(before)
                whole.put(bytes)
                whole.flip().position(before)
                if (random.nextBoolean()) whole.asReadOnlyBuffer() else whole
            }
            val places = buffers.map { it.position() to it.limit() }
            val path = GuestDexRuntime.stageBuffers(buffers.toTypedArray()).split(':').map(::File)
            assertEquals(places, buffers.map { it.position() to it.limit() })
            checkServedAlone(guest, path, sources)
            assertEquals(sources.map { it.readBytes().toList() }, path.filter { !it.name.startsWith("patch-") }.map { it.readBytes().toList() })
        }
    }

    // 52b8774: a store that adds its dex to the path, in any order and from a list it read before, keeps every rewrite ahead.
    @Test
    fun theClassPathKeepsEachRewriteAheadOfItsDex() = forAll(600) { random ->
        val dexes = List(6) { "dex$it" }
        val rewrites = dexes.associateWith { dex -> List(random.nextInt(3)) { "$dex-patch$it" } }
        val known = HashSet<Any>()
        val ours = HashSet<Any>()
        val patches = HashMap<Any, List<Any>>()
        val asked = ArrayList<Any>()
        var path: List<Any> = dexes.take(1)
        val read = arrayListOf(path)
        repeat(1 + random.nextInt(6)) {
            // What the archive writes: a list it read at some time, with its dex put anywhere or taken out.
            val old = read.random(random).toMutableList()
            val added = dexes.random(random)
            old.remove(added)
            if (random.nextInt(5) != 0) old.add(random.nextInt(old.size + 1), added)
            val own = old.filter { it in dexes }
            val next = GuestDexElements.splice(old, known, ours, patches) {
                asked += it
                rewrites.getValue(it as String)
            }
            path = next ?: old
            assertEquals(own.flatMap { rewrites.getValue(it as String) + it }, path)
            assertEquals("a change is told", path != old, next != null)
            read += path
        }
        assertEquals("asked once each", asked.toSet().size, asked.size)
    }

    private companion object {
        val NAMES = listOf(".dex", ".jar", "", ".apk", ".tmp")
        val ODD_NAMES = listOf(".d e+x", ".dex.part-1", ".é", "." + "z".repeat(10), ". ", ".0123456789a", ".dex~")
    }

    /** A DexFile without a runtime: it has the classes its file defines, and answers with a stand-in from [table]. */
    @Implements(DexFile::class)
    class FakeDexFile {
        @RealObject
        private lateinit var real: DexFile

        @Implementation
        fun loadClass(name: String, @Suppress("UNUSED_PARAMETER") loader: ClassLoader?): Class<*>? = find(name)

        @Implementation
        fun loadClassBinaryName(name: String, @Suppress("UNUSED_PARAMETER") loader: ClassLoader?, @Suppress("UNUSED_PARAMETER") suppressed: List<Throwable>?): Class<*>? = find(name)

        private fun find(name: String): Class<*>? {
            val file = File(real.name)
            val type = "L${name.replace('.', '/')};"
            table[file.path]?.let { return it[name.replace('/', '.')] }
            answers += file.path
            return if (MadeDex.classes(file).any { it.type == type }) Any::class.java else null
        }

        companion object {
            val table = HashMap<String, Map<String, Class<*>>>()
            val answers = ArrayList<String>()
        }
    }

    // 61c311d: the guest asks its own DexFile; a changed class comes from the rewrite, any other from that DexFile.
    @Test
    fun aDexFileAnswersFromItsRewriteFirst() = forAll(60) { random ->
        inFolder(context, "dexfile") { home ->
            val guest = MadeGuest(context, home, random)
            GuestDexRuntime.initialize(guest)
            GuestDex.attachDynamic(guest, MadeDex.GUEST, guest.data, guest.obb)
            val made = MadeDex(random)
            val types = List(3) { made.type("Lcom/example/S$it;", random.nextInt(3), found = true) }
            val source = made.write(File(home, "secondary.dex"), types)
            @Suppress("DEPRECATION") val dex = DexFile(source.path)
            val lineage = types.associate { it.type to it.superclass }
            repeat(5) {
                val type = MadeDex.classes(source).randomOrNull(random).takeIf { random.nextInt(5) != 0 }
                val name = type?.type?.removeSurrounding("L", ";") ?: "com/example/None"
                FakeDexFile.answers.clear()
                val got = when (random.nextInt(3)) {
                    0 -> GuestDexFiles.loadClass(dex, name.replace('/', '.'), null)
                    1 -> GuestDexFiles.loadClassBinaryName(dex, name, null, ArrayList())
                    else -> GuestDexFiles.loadClassBinaryName(dex, name, null)
                }
                assertEquals(name, type != null, got != null)
                if (type != null) {
                    val changed = DexText.of(type, DexText.Moves(guest, lineage)) != DexText.of(type)
                    if (changed) assertTrue(name, File(FakeDexFile.answers.last()).name.startsWith("patch-"))
                }
            }
        }
    }

    /** A loader that has [own] classes, made up on demand, and [lent] ones another loader made. */
    private class Place(parent: ClassLoader?, private val own: Set<String>, private val lent: Map<String, Class<*>> = emptyMap()) : ClassLoader(parent) {
        fun classes(): Map<String, Class<*>> = own.associateWith(::loadClass)

        override fun findClass(name: String): Class<*> {
            lent[name]?.let { return it }
            if (name !in own) throw ClassNotFoundException(name)
            val bytes = ByteArrayOutputStream()
            DataOutputStream(bytes).apply {
                writeInt(0xCAFEBABE.toInt())
                writeInt(52)
                writeShort(5)
                for ((text, index) in listOf(name.replace('.', '/') to 2, "java/lang/Object" to 4)) {
                    writeByte(7)
                    writeShort(index)
                    writeByte(1)
                    writeUTF(text)
                }
                for (word in listOf(0x21, 1, 3, 0, 0, 0, 0)) writeShort(word)
            }
            return defineClass(name, bytes.toByteArray(), 0, bytes.size())
        }
    }

    // df75de4 (our androidx reached an archive through the parent), ca28a23 (the platform's Apache client goes ahead of
    // the archive's stubs), and the two classes the container brings itself.
    @Test
    fun aClassComesFromWhereADeviceTakesIt() = forAll(150) { random ->
        inFolder(context, "loader") { home ->
            val names = listOf(
                "androidx.core.view.A", "org.apache.http.B", "com.game.C", "android.app.D", "dev.armbat.Guest", "dev.armbatx.E",
                "android.app.NativeActivity", "android.telephony.TelephonyManager", "com.lib.Shared",
            )
            fun some(chance: Int = 2) = names.filter { random.nextInt(chance) == 0 }.toSet()
            val platformHas = some(3) - setOf("com.game.C")
            val libraryHas = some(3)
            val jarHas = some().takeIf { random.nextBoolean() }
            val archiveHas = some()
            val containerHas = some() - libraryHas
            val platform = Place(null, platformHas)
            val libraries = Place(platform, libraryHas - platformHas)
            val container = Place(platform, containerHas - platformHas, libraries.classes())
            val archive = File(home, "game.dex").apply { writeText("dex") }
            val jar = File(home, "http.jar").apply { writeText("jar") }
            FakeDexFile.table[archive.path] = Place(null, archiveHas).classes()
            FakeDexFile.table[jar.path] = Place(null, jarHas.orEmpty()).classes()
            try {
                val loader = GuestLauncher.GuestClassLoader(archive.path, home.path, null, container, "$home/game.apk", jar.path.takeIf { jarHas != null })
                for (name in names.shuffled(random)) {
                    val ours = name.startsWith("dev.armbat.")
                    val behind = if (name in platformHas) platform else if (name in libraryHas) libraries else if (name in containerHas && ours) container else null
                    val alone = name == "android.app.NativeActivity" || name == "android.telephony.TelephonyManager"
                    val from = when {
                        name in archiveHas && alone -> FakeDexFile.table.getValue(archive.path)[name]
                        alone -> null
                        name in platformHas -> platform.loadClass(name)
                        name in jarHas.orEmpty() -> FakeDexFile.table.getValue(jar.path)[name]
                        name in archiveHas -> FakeDexFile.table.getValue(archive.path)[name]
                        else -> behind?.loadClass(name)
                    }
                    assertSame(name, from, runCatching { loader.loadClass(name) }.getOrElse { if (it is ClassNotFoundException) null else throw it })
                    // An archive that puts a loader of its own in the parent's place asks the parent itself.
                    assertSame("parent: $name", behind?.loadClass(name), runCatching { loader.parent.loadClass(name) }.getOrElse { if (it is ClassNotFoundException) null else throw it })
                }
            } finally {
                FakeDexFile.table.clear()
            }
        }
    }

    // 24aa917, ca28a23: both rules turn on the archive's target SDK; an unknown one is taken for the current one.
    @Test
    fun theTargetSdkPicksTheReadOnlyRuleAndTheApacheClient() = forAll(300) { random ->
        val target = if (random.nextBoolean()) listOf(0, -1, 1, 27, 28, 33, 34, Int.MAX_VALUE).random(random) else random.nextInt(-3, 40)
        val behaves = if (target < 1) Int.MAX_VALUE else target
        assertEquals("$target", behaves > 33, GuestLauncher.enforcesReadOnlyDex(target))
        val files = listOf("/system/framework/android.test.base.jar", "/apex/x/org.apache.http.legacy.jar", "/x/my.org.apache.http.legacy.jar", "/system/framework/org.apache.http.legacy.jar.prof")
        val listed = files.filter { random.nextBoolean() }.shuffled(random)
        val expected = if (behaves < 28) listed.firstOrNull { it.endsWith("/org.apache.http.legacy.jar") } else null
        assertEquals("$target $listed", expected, GuestLauncher.apacheHttpLegacy(listed.toTypedArray(), target))
    }
}
