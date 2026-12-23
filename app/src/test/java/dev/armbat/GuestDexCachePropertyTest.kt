// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.net.Uri
import android.os.Build
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.ClassDef
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef
import com.android.tools.smali.dexlib2.immutable.ImmutableField
import com.android.tools.smali.dexlib2.immutable.ImmutableMethod
import com.android.tools.smali.dexlib2.immutable.ImmutableMethodImplementation
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction11x
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction21c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableStringReference
import com.android.tools.smali.dexlib2.immutable.value.ImmutableIntEncodedValue
import java.io.File
import java.io.FileInputStream
import java.io.FileNotFoundException
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.util.ReflectionHelpers

/**
 * What the kept rewrites (GuestDex's launch folders, the files beside a run-time dex, GuestDexStore) may answer: what a
 * rewrite made now would be, whatever ran before and whatever a crash left behind.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestDexCachePropertyTest {
    private val context = RuntimeEnvironment.getApplication()

    private fun game(random: Random, made: MadeDex): List<List<ClassDef>> = List(1 + random.nextInt(2)) { dex ->
        List(1 + random.nextInt(2)) { made.type("Lcom/example/D${dex}C$it;", pieces = 1 + random.nextInt(2), found = true) }
    }

    /** A path inside one tree the container uses: with that tree it stays, with the other it is moved. */
    private fun inside(random: Random): ClassDef {
        val path = listOf("/storage/emulated/0/armbat", "/storage/emulated/0/Android/data/dev.armbat.debug/files/armbat").random(random) + "/save"
        val code = listOf(
            ImmutableInstruction21c(Opcode.CONST_STRING, 0, ImmutableStringReference(path)),
            ImmutableInstruction11x(Opcode.RETURN_OBJECT, 0),
        )
        val folder = ImmutableMethod(
            "Lcom/example/Inside;", "folder", emptyList(), "Ljava/lang/String;", 9, emptySet(), emptySet(),
            ImmutableMethodImplementation(1, code, emptyList(), emptyList()),
        )
        return ImmutableClassDef("Lcom/example/Inside;", 1, "Ljava/lang/Object;", emptyList(), null, emptySet(), emptyList(), listOf(folder))
    }

    /** An archive as a small update leaves it: every name and every size as before, one number in the code another. */
    private class Version(made: MadeDex, code: List<List<ClassDef>>, home: File, val number: Int) {
        val dexes = code.mapIndexed { dex, types -> made.write(File(home, "v$number-$dex.dex"), types.map(::numbered)) }

        private fun numbered(type: ClassDef) = ImmutableClassDef(
            type.type, type.accessFlags, type.superclass, type.interfaces, type.sourceFile, type.annotations,
            type.fields.map { field ->
                if (field.name != "n") field else ImmutableField(
                    field.definingClass, field.name, field.type, field.accessFlags, ImmutableIntEncodedValue(0x11111111 * (number + 1)), emptySet(), emptySet(),
                )
            },
            type.methods,
        )

        fun install(guest: MadeGuest): File = guest.archive("game", dexes.mapIndexed { i, it -> (if (i == 0) "classes.dex" else "classes${i + 1}.dex") to it })
    }

    // 97057a7: the key has to hold all a rewrite depends on: the archive's bytes, the system build, this install's tree.
    @Test
    fun aKeptRewriteAnswersOnlyForWhatItWasMadeFrom() = forAll(30) { random ->
        inFolder(context, "kept") { home ->
            val made = MadeDex(random)
            val code = game(random, made).let { listOf(it.first() + inside(random)) + it.drop(1) }
            val versions = List(2) { Version(made, code, home, it) }
            val folders = HashMap<List<Any>, String>()
            repeat(5) {
                // The rewrite asks the platform what its own classes descend from, so an update of the phone starts over.
                val system = "phone/${random.nextInt(2)}"
                ReflectionHelpers.setStaticField(Build::class.java, "FINGERPRINT", system)
                val guest = MadeGuest(context, home, random)
                val version = versions.random(random)
                val apk = version.install(guest)
                val loaded = GuestDex.prepare(guest, apk.path, MadeDex.GUEST, guest.data, guest.obb)
                checkServed(guest, loaded, version.dexes)
                val inputs = listOf(system, guest.root, version.number)
                val folder = loaded.first().parentFile!!.name
                assertEquals("$inputs", folder, folders.getOrPut(inputs) { folder })
                assertEquals("one folder for each of $folders", folders.size, folders.values.toSet().size)
            }
        }
    }

    // A phone that dies while files are written leaves some short, empty or missing.
    @Test
    fun aCutOrMissingFileOfTheCacheIsNeverLoaded() = forAll(80) { random ->
        inFolder(context, "cut") { home ->
            val made = MadeDex(random)
            val version = Version(made, game(random, made), home, 0)
            val guest = MadeGuest(context, home, random)
            val apk = version.install(guest)
            GuestDex.prepare(guest, apk.path, MadeDex.GUEST, guest.data, guest.obb)
            repeat(1 + random.nextInt(2)) {
                spoil(listOf(File(home, "files/dex"), File(home, "files/dexstore")), random)
            }
            checkServed(guest, GuestDex.prepare(guest, apk.path, MadeDex.GUEST, guest.data, guest.obb), version.dexes)
        }
    }

    // The same for a dex the guest unpacks itself, whose rewrite is kept beside the staged copy.
    @Test
    fun aCutRewriteOfARunTimeDexIsNeverLoaded() = forAll(80) { random ->
        inFolder(context, "dynamic") { home ->
            val made = MadeDex(random)
            val dex = made.write(File(home, "ads.dex"), listOf(made.type("Lcom/example/Ad;", pieces = 1 + random.nextInt(2), found = true)))
            fun load(): List<File> {
                // Every launch may have another tree: the rewrites beside the dex are for one of them.
                val guest = MadeGuest(context, home, random)
                GuestDexRuntime.initialize(guest)
                GuestDex.attachDynamic(guest, MadeDex.GUEST, guest.data, guest.obb)
                val path = GuestDexRuntime.stageDexPath(dex.path).split(':').map(::File)
                checkServed(guest, path, listOf(dex))
                return path
            }
            load()
            if (random.nextInt(4) != 0) spoil(listOf(File(home, "code/guest-dex"), File(home, "files/dexstore")), random)
            load()
        }
    }

    /** Does to one file under [roots] what a crash or a full disk does. */
    private fun spoil(roots: List<File>, random: Random) {
        val file = roots.flatMap { it.walk() }.filter { it.isFile }.sortedBy { it.path }.randomOrNull(random) ?: return
        val bytes = file.readBytes()
        when (random.nextInt(4)) {
            0 -> file.delete()
            else -> {
                file.setWritable(true)
                file.writeBytes(bytes.copyOf(if (bytes.isEmpty()) 0 else random.nextInt(bytes.size)))
                file.setReadOnly()
            }
        }
    }

    // The store as a plain map, with the least recently used entries gone past the 64 it keeps.
    @Test
    fun theStoreIsAMapOfTheLastUsedEntries() = forAll(4) { random ->
        inFolder(context, "store") { home ->
            val guest = MadeGuest(context, home, random)
            val model = LinkedHashMap<String, Map<String, String>>()
            val names = List(75) { "com.game${it % 7}-" + "%064x".format(it) }
            var clock = 1_000_000_000L
            repeat(110) { step ->
                val name = if (step < 70) names[step] else names.random(random)
                val stored = if (random.nextInt(3) == 0 && step >= 70) GuestDexStore.find(guest, name) else {
                    val files = List(random.nextInt(3)) { "patch-classes$it.dex" to random.text(20) }.toMap()
                    GuestDexStore.publish(guest, name) { folder ->
                        files.forEach { (file, text) -> File(folder, file).writeText(text) }
                        // Not a patch: it does not belong into an entry's list.
                        if (random.nextInt(4) == 0) File(folder, "note.txt").writeText("x")
                    }.also { if (name !in model) model[name] = files }
                }
                val kept = model.remove(name)
                assertEquals(name, kept, stored?.associate { it.name to it.readText() })
                if (kept != null) {
                    model[name] = kept
                    // Writing and finding both count as use; the clock here only makes the order certain.
                    val entry = File(GuestDexStore.root(guest), name)
                    assertTrue("$name was not marked as used", entry.lastModified() > clock)
                    clock += 5_000
                    entry.setLastModified(clock)
                }
                while (model.size > 64) model.remove(model.keys.first())
                assertEquals(model.keys, GuestDexStore.root(guest).list().orEmpty().toSet())
            }
        }
    }

    // A write that fails half way leaves neither an entry nor its folder.
    @Test
    fun aFailedWriteLeavesNothing() = forAll(60) { random ->
        inFolder(context, "failed") { home ->
            val guest = MadeGuest(context, home, random)
            val name = "com.game-" + "%064x".format(random.nextInt())
            val failure = runCatching {
                GuestDexStore.publish(guest, name) { folder ->
                    repeat(random.nextInt(3)) { File(folder, "patch-$it.dex").writeText("x") }
                    throw java.io.IOException("full")
                }
            }.exceptionOrNull()
            assertEquals("full", failure?.message)
            assertNull(GuestDexStore.find(guest, name))
            assertEquals(emptyList<String>(), GuestDexStore.root(guest).list().orEmpty().toList())
        }
    }

    // The provider is open to every app signed like this one: no name it takes may lead out of the store.
    @Test
    fun theProviderServesOnlyEntryFiles() = forAll(200) { random ->
        inFolder(context, "provider") { home ->
            val guest = MadeGuest(context, home, random)
            val name = "com.game-" + "%064x".format(7)
            val stored = GuestDexStore.publish(guest, name) { File(it, "patch-classes.dex").writeText("patch") }.single()
            File(home, "files/secret").writeText("secret")
            File(GuestDexStore.root(guest), "loose").writeText("secret")
            val provider = object : GuestDexStoreProvider() {
                override fun storeRoot(context: android.content.Context) = GuestDexStore.root(guest)
            }
            provider.attachInfo(context, android.content.pm.ProviderInfo().also { it.authority = "x.dexstore"; it.exported = true })
            val pieces = listOf(name, "patch-classes.dex", ".ok", "..", ".", "loose", "secret", "../secret", "$name/../../secret", "patch-../../secret", "", "patch-", "\u0000", random.text(8))
            val path = if (random.nextInt(3) == 0) listOf(name, listOf("patch-classes.dex", ".ok").random(random)) else List(random.nextInt(4)) { pieces.random(random) }
            val uri = Uri.Builder().scheme("content").authority("x.dexstore").apply { path.forEach(::appendPath) }.build()
            val allowed = mapOf("patch-classes.dex" to stored, ".ok" to File(stored.parentFile, ".ok"))
            val expected = uri.pathSegments.takeIf { it.size == 2 && it[0] == name }?.let { allowed[it[1]] }
            val answer = try {
                provider.openFile(uri, "r").use { FileInputStream(it.fileDescriptor).readBytes() }
            } catch (refused: FileNotFoundException) {
                null
            }
            assertArrayEquals("$path", expected?.readBytes(), answer)
            for (mode in listOf("w", "rw", "rwt", "wa", "")) {
                val refused = runCatching { provider.openFile(uri, mode).close() }.exceptionOrNull()
                assertTrue("$mode: $refused", refused is SecurityException || expected == null && refused is FileNotFoundException)
            }
        }
    }

    // 71b93a7: the debug and the release names, and the dotted names below them, are the container; a longer word is not.
    @Test
    fun anInstallOfTheContainerIsKnownByWholeNameParts() = forAll(2000) { random ->
        val own = listOf("dev.armbat", BuildConfig.RELEASE_APPLICATION_ID).random(random)
        val name = own.dropLast(if (random.nextInt(4) == 0) 1 else 0) + listOf("", ".debug", ".debug.t1", "x", "2.debug", "-x", ".").random(random)
        val parts = name.split('.')
        val expected = listOf("dev.armbat", BuildConfig.RELEASE_APPLICATION_ID).any { it.split('.') == parts.take(it.split('.').size) }
        assertEquals(name, expected, GuestDexStore.isContainer(name))
        assertEquals("a.$name", false, GuestDexStore.isContainer("a.$name"))
    }
}
