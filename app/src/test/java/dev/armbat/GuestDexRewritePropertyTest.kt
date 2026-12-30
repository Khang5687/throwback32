// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.ContextWrapper
import android.content.res.AssetManager
import com.android.tools.smali.dexlib2.DexFileFactory
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.Opcodes
import com.android.tools.smali.dexlib2.builder.MethodImplementationBuilder
import com.android.tools.smali.dexlib2.builder.SwitchLabelElement
import com.android.tools.smali.dexlib2.builder.instruction.BuilderArrayPayload
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction10t
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction10x
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction11n
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction11x
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction12x
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction21c
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction21t
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction22x
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction23x
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction31c
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction31t
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction35c
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction3rc
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction45cc
import com.android.tools.smali.dexlib2.builder.instruction.BuilderInstruction51l
import com.android.tools.smali.dexlib2.builder.instruction.BuilderPackedSwitchPayload
import com.android.tools.smali.dexlib2.builder.instruction.BuilderSparseSwitchPayload
import com.android.tools.smali.dexlib2.iface.Annotation
import com.android.tools.smali.dexlib2.iface.ClassDef
import com.android.tools.smali.dexlib2.iface.DexFile
import com.android.tools.smali.dexlib2.iface.Method
import com.android.tools.smali.dexlib2.iface.MethodImplementation
import com.android.tools.smali.dexlib2.iface.debug.EndLocal
import com.android.tools.smali.dexlib2.iface.debug.LineNumber
import com.android.tools.smali.dexlib2.iface.debug.StartLocal
import com.android.tools.smali.dexlib2.iface.instruction.DualReferenceInstruction
import com.android.tools.smali.dexlib2.iface.instruction.FiveRegisterInstruction
import com.android.tools.smali.dexlib2.iface.instruction.Instruction
import com.android.tools.smali.dexlib2.iface.instruction.OffsetInstruction
import com.android.tools.smali.dexlib2.iface.instruction.OneRegisterInstruction
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.instruction.RegisterRangeInstruction
import com.android.tools.smali.dexlib2.iface.instruction.SwitchPayload
import com.android.tools.smali.dexlib2.iface.instruction.ThreeRegisterInstruction
import com.android.tools.smali.dexlib2.iface.instruction.TwoRegisterInstruction
import com.android.tools.smali.dexlib2.iface.instruction.WideLiteralInstruction
import com.android.tools.smali.dexlib2.iface.instruction.formats.ArrayPayload
import com.android.tools.smali.dexlib2.iface.reference.FieldReference
import com.android.tools.smali.dexlib2.iface.reference.MethodProtoReference
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.iface.reference.Reference
import com.android.tools.smali.dexlib2.iface.reference.StringReference
import com.android.tools.smali.dexlib2.iface.reference.TypeReference
import com.android.tools.smali.dexlib2.iface.value.ArrayEncodedValue
import com.android.tools.smali.dexlib2.iface.value.EncodedValue
import com.android.tools.smali.dexlib2.iface.value.IntEncodedValue
import com.android.tools.smali.dexlib2.iface.value.StringEncodedValue
import com.android.tools.smali.dexlib2.immutable.ImmutableAnnotation
import com.android.tools.smali.dexlib2.immutable.ImmutableAnnotationElement
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef
import com.android.tools.smali.dexlib2.immutable.ImmutableDexFile
import com.android.tools.smali.dexlib2.immutable.ImmutableField
import com.android.tools.smali.dexlib2.immutable.ImmutableMethod
import com.android.tools.smali.dexlib2.immutable.ImmutableMethodParameter
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableFieldReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodProtoReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableStringReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableTypeReference
import com.android.tools.smali.dexlib2.immutable.value.ImmutableArrayEncodedValue
import com.android.tools.smali.dexlib2.immutable.value.ImmutableIntEncodedValue
import com.android.tools.smali.dexlib2.immutable.value.ImmutableStringEncodedValue
import java.io.File
import java.security.MessageDigest
import java.util.zip.Adler32
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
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
import org.robolectric.shadows.ShadowEnvironment

/**
 * What the rewrite (GuestDex) may do to a guest's code: move the calls whose answer belongs to the container, name the
 * container's folders, build its class loaders, and nothing else. Every made-up archive goes through
 * [GuestDex.prepare], and the classes its class path serves are compared, line by line, with the archive's own.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestDexRewritePropertyTest {
    private val context = RuntimeEnvironment.getApplication()

    // 6dad1bc (range calls lost their registers), 1ef130f (only changed classes are written), e9f728b (the wrong
    // cpuinfo), f392114 (a loader typed as the platform's final class).
    @Test
    fun theGuestRunsItsOwnCodeWithOnlyTheKnownCallsMoved() = forAll(120) { random ->
        val made = MadeDex(random)
        val dexes = List(1 + random.nextInt(3)) { dex ->
            List(1 + random.nextInt(3)) { made.type("Lcom/example/D${dex}C$it;", pieces = random.nextInt(4), found = true) }
        }
        compare(random, made, dexes)
    }

    // The scan that skips a dex without anything to change has to know every call the rewrite moves.
    @Test
    fun aDexWithOneThingToChangeIsChanged() = forAll(120) { random ->
        val made = MadeDex(random)
        compare(random, made, listOf(listOf(made.type("Lcom/example/Only;", pieces = 1, found = false))))
    }

    // Drawn at random, a call can stay out of all the cases above; here every one is in every case.
    @Test
    fun everyKnownCallIsMovedAndNoNeighbour() = forAll(30) { random ->
        val made = MadeDex(random)
        compare(random, made, listOf(listOf(made.calls("Lcom/example/All;"))))
    }

    // new X(path ?: return null): the archive leaves between the allocation and its constructor on one path only.
    @Test
    fun aConstructorFollowsItsAllocationOnEveryPath() = forAll(120) { random ->
        val made = MadeDex(random, leaves = true)
        compare(random, made, listOf(List(2) { made.type("Lcom/example/L$it;", pieces = 1 + random.nextInt(3), found = true) }))
    }

    // Code for Android 8 and later holds instructions the older formats do not have.
    @Test
    fun newerInstructionsStayWhatTheyAre() = forAll(60) { random ->
        val made = MadeDex(random, version = listOf(38, 39).random(random))
        compare(random, made, listOf(List(2) { made.type("Lcom/example/N$it;", pieces = 1 + random.nextInt(4), found = true) }))
    }

    // d8 turns `static String DIR = "/sdcard/x"` into the field's stored first value: no const-string is left.
    @Test
    fun aPathInAFieldsFirstValueIsThePathInTheCode() = forAll(60) { random ->
        val made = MadeDex(random, fieldPaths = true)
        compare(random, made, listOf(List(2) { made.type("Lcom/example/F$it;", pieces = random.nextInt(3), found = true) }))
    }

    // ART reads classes.dex, classes2.dex, ... up to the first number missing, and a class comes from the first of them.
    @Test
    fun aClassInTwoDexFilesComesFromTheOneADeviceTakes() = forAll(40) { random ->
        val made = MadeDex(random)
        val count = if (random.nextInt(4) == 0) 11 else 2 + random.nextInt(2)
        val shared = "Lcom/example/Twice;"
        val dexes = List(count) { dex ->
            listOf(made.type("Lcom/example/D$dex;", pieces = 1, found = true)) +
                if (random.nextInt(3) != 0) listOf(made.type(shared, pieces = random.nextInt(3), found = true)) else emptyList()
        }
        compare(random, made, dexes, gap = random.nextInt(4) == 0)
    }

    // 97057a7 and the store: a rewrite is an input like any other, and has nothing left to change.
    @Test
    fun rewritingARewriteChangesNothing() = forAll(40) { random ->
        val made = MadeDex(random)
        inFolder(context, "twice") { home ->
            val guest = MadeGuest(context, home, random)
            val dex = made.write(File(home, "one.dex"), List(2) { made.type("Lcom/example/T$it;", 2, found = true) })
            GuestDex.attachDynamic(guest, MadeDex.GUEST, guest.data, guest.obb)
            val once = GuestDex.rewriteDynamic(dex) ?: return@inFolder
            val again = GuestDex.rewriteDynamic(once.copyTo(File(home, "two.dex"))) ?: return@inFolder
            val first = MadeDex.classes(once).associateBy { it.type }
            for (type in MadeDex.classes(again)) {
                assertEquals(DexText.of(first.getValue(type.type)), DexText.of(type))
            }
        }
    }

    // A dex cut or damaged on the way: the guest's loader gets the file itself and at most a whole rewrite, never an error.
    @Test
    fun aDamagedDexIsRefusedAndNeverRewrittenInHalf() = forAll(100) { random ->
        val made = MadeDex(random)
        inFolder(context, "damaged") { home ->
            val guest = MadeGuest(context, home, random)
            val whole = made.write(File(home, "one.dex"), listOf(made.type("Lcom/example/A;", 3, found = true))).readBytes()
            val bytes = damaged(whole, random)
            val file = File(home, "sent.dex").apply { writeBytes(bytes) }
            GuestDexRuntime.initialize(guest)
            GuestDex.attachDynamic(guest, MadeDex.GUEST, guest.data, guest.obb)
            val path = GuestDexRuntime.stageDexPath(file.absolutePath).split(':').map(::File)
            assertArrayEquals(bytes, path.last().readBytes())
            assertTrue("$path", path.size <= 2)
            path.dropLast(1).forEach { assertNull(DexCheck.problem(it.readBytes())) }
        }
    }

    // The scan answers from the string table alone; dexlib2 reads the same table.
    @Test
    fun theScanFindsWhatTheStringTableHolds() = forAll(100) { random ->
        val made = MadeDex(random)
        inFolder(context, "scan") { home ->
            val file = made.write(File(home, "one.dex"), listOf(made.type("Lcom/example/A;", 2, found = false)))
            val strings = made.strings(file)
            val wanted = List(1 + random.nextInt(3)) {
                val from = if (random.nextBoolean()) strings.random(random) else "/none/${random.text(5, "/")}"
                from.take(1 + random.nextInt(from.length.coerceAtLeast(1))).filter { it.code in 1..127 }.ifEmpty { "/none" }
            }
            val bytes = file.readBytes()
            assertEquals("$wanted", strings.any { text -> wanted.any(text::startsWith) }, GuestDexScan.containsAny(bytes, wanted))
            // A damaged table may answer anything but an exception; a cut one never hides a string it still holds.
            val broken = damaged(bytes, random)
            GuestDexScan.containsAny(broken, wanted)
            if (strings.any { text -> wanted.any(text::startsWith) }) {
                assertTrue("cut", GuestDexScan.containsAny(bytes.copyOf(random.nextInt(bytes.size)), wanted))
            }
        }
    }

    private fun damaged(whole: ByteArray, random: Random): ByteArray = when (random.nextInt(3)) {
        0 -> whole.copyOf(random.nextInt(whole.size))
        1 -> whole.copyOf().also { bytes ->
            // A count or an offset of the header, or a word of the tables behind it.
            val at = (if (random.nextBoolean()) 8 + random.nextInt(26) else random.nextInt(whole.size / 4)) * 4
            val word = listOf(0, 1, -1, whole.size, whole.size - 1, Int.MAX_VALUE, Int.MIN_VALUE, random.nextInt()).random(random)
            for (i in 0..3) bytes[at + i] = (word shr (8 * i)).toByte()
        }
        else -> whole.copyOf().also { bytes -> repeat(1 + random.nextInt(4)) { bytes[random.nextInt(bytes.size)] = random.nextInt().toByte() } }
    }

    /** Prepares an archive of [dexes] and holds every class it serves against the class a device would take. */
    private fun compare(random: Random, made: MadeDex, dexes: List<List<ClassDef>>, gap: Boolean = false) =
        inFolder(context, "rewrite") { home ->
            val guest = MadeGuest(context, home, random)
            val names = dexes.indices.map { if (it == 0) "classes.dex" else "classes${it + if (gap && it == dexes.lastIndex) 2 else 1}.dex" }
            val sources = names.zip(dexes) { name, types -> made.write(File(home, "src-$name"), types) }
            val apk = guest.archive("game", names.zip(sources))
            val loaded = GuestDex.prepare(guest, apk.absolutePath, MadeDex.GUEST, guest.data, guest.obb)
            checkServed(guest, loaded, if (gap) sources.dropLast(1) else sources, sources)
            if (gap) {
                val device = sources.dropLast(1).flatMap(MadeDex::classes).map { it.type }
                val beyond = MadeDex.classes(sources.last()).map { it.type } - device.toSet()
                val served = loaded.flatMap(MadeDex::classes).map { it.type }
                assertTrue("$beyond, which a device does not load", beyond.none { it in served })
            }
        }
}

/**
 * Holds the classes a loader takes from [loaded], in order, against those a device takes from [sources]: every file is a
 * whole dex, every class is there, and its code is the archive's own with only the known calls moved. [archive] is what
 * the lineage of a class is read from.
 */
internal fun checkServed(guest: MadeGuest, loaded: List<File>, sources: List<File>, archive: List<File> = sources, only: Set<String>? = null) {
    val served = LinkedHashMap<String, ClassDef>()
    for (file in loaded) {
        assertNull(file.name, DexCheck.problem(file.readBytes()))
        assertTrue("${file.name} can be written", java.nio.file.Files.getPosixFilePermissions(file.toPath()).none { it.name.endsWith("WRITE") })
        MadeDex.classes(file).forEach { served.putIfAbsent(it.type, it) }
    }
    val device = LinkedHashMap<String, ClassDef>()
    for (source in sources) MadeDex.classes(source).forEach { device.putIfAbsent(it.type, it) }
    val lineage = HashMap<String, String?>()
    for (source in archive) MadeDex.classes(source).forEach { lineage.putIfAbsent(it.type, it.superclass) }
    for ((name, type) in device) {
        if (only != null && name !in only) continue
        val got = served[name] ?: throw AssertionError("$name is gone")
        val want = DexText.of(type, DexText.Moves(guest, lineage))
        assertEquals(name, want.joinToString("\n"), DexText.of(got).joinToString("\n"))
    }
}

/** Runs [body] in a folder of its own, gone after it. */
internal fun <T> inFolder(context: Context, name: String, body: (File) -> T): T {
    val home = File(context.cacheDir, "prop-$name").apply {
        deleteRecursively()
        mkdirs()
    }
    try {
        return body(home)
    } finally {
        home.deleteRecursively()
    }
}

/** An install of the container with folders of its own, and the guest it runs. */
internal class MadeGuest(base: Context, val home: File, random: Random) : ContextWrapper(base) {
    // The shared tree as a phone has it, or a debug build's private one.
    val root: String = if (random.nextBoolean()) "/storage/emulated/0/armbat" else "/storage/emulated/0/Android/data/dev.armbat.debug/files/armbat"
    // The private folder of a game added new, or of one from an earlier build (GuestStorage).
    val data = File(root, listOf("Android/private", "Android/data").random(random) + "/${MadeDex.GUEST}")
    val obb = File(root, "Android/obb/${MadeDex.GUEST}")
    val cpuInfo: String get() = File(codeCacheDir, "cpuinfo").absolutePath

    init {
        ShadowEnvironment.setExternalStorageDirectory(File(root).parentFile!!.toPath())
    }

    override fun getFilesDir(): File = File(home, "files").apply { mkdirs() }
    override fun getCodeCacheDir(): File = File(home, "code").apply { mkdirs() }
    override fun getApplicationContext(): Context = this
    override fun getAssets(): AssetManager = platformAssets(baseContext)

    /** An archive with these dex files, written as `name`.apk. */
    fun archive(name: String, dexes: List<Pair<String, File>>): File {
        val apk = File(home, "$name.apk")
        ZipOutputStream(apk.outputStream()).use { zip ->
            for ((entry, file) in dexes) {
                zip.putNextEntry(ZipEntry(entry))
                zip.write(file.readBytes())
                zip.closeEntry()
            }
        }
        return apk
    }

    /** Where a file a guest names on a device is in this install: the shared storage is the tree, its private folder [data]. */
    fun place(path: String): String {
        if (path == root || path.startsWith("$root/")) return path
        val parts = path.split('/')
        for (storage in STORAGE) {
            val whole = storage.split('/')
            if (parts.take(whole.size) == whole) return (listOf(root) + parts.drop(whole.size)).joinToString("/")
        }
        for (own in OWN) {
            val whole = own.split('/')
            if (parts.take(whole.size) == whole) return (listOf(data.path) + parts.drop(whole.size)).joinToString("/")
        }
        return if (path == "/proc/cpuinfo") cpuInfo else path
    }

    companion object {
        val STORAGE = listOf("/storage/emulated/0", "/storage/self/primary", "/storage/sdcard0", "/storage/sdcard", "/mnt/sdcard", "/sdcard")
        val OWN = listOf("/data/data/${MadeDex.GUEST}", "/data/user/0/${MadeDex.GUEST}")
        private var assets: AssetManager? = null

        /** Assets with the container's platform dex: a plain unit test run has none. */
        fun platformAssets(context: Context): AssetManager = assets ?: run {
            val zip = File(context.filesDir, "platform-assets.zip")
            val platform = ImmutableClassDef("Landroid/app/NativeActivity;", 1, "Ljava/lang/Object;", null, null, null, null, null)
            val dex = File(context.filesDir, "platform.dex")
            DexFileFactory.writeDexFile(dex.path, ImmutableDexFile(Opcodes.forApi(20), listOf(platform)))
            ZipOutputStream(zip.outputStream()).use {
                it.putNextEntry(ZipEntry("assets/guestplatform.dex"))
                it.write(dex.readBytes())
                it.closeEntry()
            }
            val made = AssetManager::class.java.getDeclaredConstructor().apply { isAccessible = true }.newInstance()
            AssetManager::class.java.getMethod("addAssetPath", String::class.java).invoke(made, zip.path)
            made.also { assets = it }
        }
    }
}

/** A platform call: `Lowner;`, name, parameters, result, and how it is called. */
internal class PlatformCall(val owner: String, val name: String, val parameters: List<String>, val result: String, val opcode: Opcode) {
    val words = parameters.sumOf { if (it == "J" || it == "D") 2L else 1L }.toInt() + if (opcode == Opcode.INVOKE_STATIC) 0 else 1
    val reference = ImmutableMethodReference(owner, name, parameters, result)
}

/** Classes as a compiler lays them out: mostly plain code, with the calls and strings the rewrite looks for in between. */
internal class MadeDex(
    private val random: Random,
    private val version: Int = listOf(35, 37).random(random),
    private val leaves: Boolean = false,
    private val fieldPaths: Boolean = false,
) {
    fun write(file: File, types: List<ClassDef>): File {
        DexFileFactory.writeDexFile(file.path, ImmutableDexFile(Opcodes.forDexVersion(version), types))
        return file
    }

    fun strings(file: File): List<String> =
        (DexFileFactory.loadDexFile(file, null as Opcodes?) as com.android.tools.smali.dexlib2.dexbacked.DexBackedDexFile).stringSection.toList()

    /** A path a game may write down: any spelling of its folders, one that only looks like it, or plain text. */
    fun path(): String {
        val end = listOf("", "/", "/save.dat", "/Android/data/$GUEST/files/x", "/Android/obb/$GUEST/main.1.obb", "/é漢\uD83C\uDFAE", "x", "2/y").random(random)
        val start = (MadeGuest.STORAGE + MadeGuest.OWN + listOf(
            "/proc/cpuinfo", "/proc/meminfo", "/storage/emulated/0/armbat", "/data/data/com.other", "/system/lib", "sdcard", "@@tb32", "",
        )).random(random)
        if (start == "/proc/cpuinfo") return start
        return if (random.nextInt(4) == 0) random.text(12) else start + end
    }

    /** A class with [pieces] things in its code; [found] puts a string into it that every scan looks for. */
    fun type(name: String, pieces: Int, found: Boolean): ClassDef {
        // A game's own loader: its constructors call the very constructor that is moved after a `new`.
        val parent = if (leaves && random.nextBoolean()) DEX_LOADER else if (pieces > 0 && random.nextInt(4) == 0) {
            listOf(DEX_LOADER, "Landroid/app/Dialog;", "Landroid/app/Activity;", "Landroid/widget/Toast;", "Lcom/example/D0C0;").random(random).takeIf { it != name }
        } else {
            null
        } ?: "Ljava/lang/Object;"
        val methods = ArrayList<Method>()
        val per = if (pieces == 0) emptyList() else List(pieces) { random.nextInt(2) }
        for (index in 0..1) {
            val here = per.count { it == index }
            if (here > 0 || index == 0) methods += method(name, "m$index", 9, "V", here, null)
        }
        if (parent == DEX_LOADER) methods += method(name, "<init>", 0x10001, "V", random.nextInt(2), DEX_LOADER)
        if (found) methods += method(name, "known", 9, "V", 0, null, known = true)
        val fields = List(random.nextInt(3)) { index ->
            val value = when {
                fieldPaths && random.nextInt(3) != 0 -> ImmutableStringEncodedValue(path())
                random.nextBoolean() -> ImmutableStringEncodedValue(random.text(6))
                else -> null
            }
            ImmutableField(name, "f$index", "Ljava/lang/String;", 9, value, emptySet(), emptySet())
        } + ImmutableField(name, "n", "I", 9, if (random.nextBoolean()) ImmutableIntEncodedValue(random.nextInt()) else null, emptySet(), emptySet()) +
            ImmutableField(name, "v", "J", 2, null, emptySet(), emptySet())
        // What an annotation says is not a path the code opens.
        val annotations = if (random.nextInt(3) != 0) emptySet() else setOf(
            ImmutableAnnotation(
                1, "Lcom/example/Mark;",
                setOf(ImmutableAnnotationElement("value", ImmutableArrayEncodedValue(listOf(ImmutableStringEncodedValue(path()), ImmutableIntEncodedValue(random.nextInt())))))
            ),
        )
        return ImmutableClassDef(
            name, 1, parent, if (random.nextBoolean()) listOf("Ljava/lang/Runnable;") else null,
            if (random.nextBoolean()) "A.java" else null, annotations, fields, methods,
        )
    }

    /** A class with every call of both lists, in any order. */
    fun calls(name: String): ClassDef =
        ImmutableClassDef(name, 1, "Ljava/lang/Object;", null, null, emptySet(), emptyList(), listOf(method(name, "all", 9, "V", 0, null, calls = (MOVED + STAYS).shuffled(random))))

    private fun method(
        owner: String, name: String, access: Int, result: String, pieces: Int, superInit: String?, known: Boolean = false, calls: List<PlatformCall> = emptyList(),
    ): Method {
        val parameters = if (superInit != null) LOADER_PARAMETERS else List(random.nextInt(3)) { listOf("I", "J", "Ljava/lang/String;").random(random) }
        val ins = parameters.sumOf { if (it == "J") 2L else 1L }.toInt() + if (access and 8 != 0) 0 else 1
        val registers = 10 + ins + random.nextInt(if (random.nextBoolean()) 4 else 24)
        val body = Body(MethodImplementationBuilder(registers), registers - ins, owner, superInit != null)
        if (superInit != null) {
            // super(...): the object is this method's own, not one it made.
            body.construct(superInit, LOADER_PARAMETERS, registers - ins, range = true)
        }
        if (known) body.out.addInstruction(BuilderInstruction21c(Opcode.CONST_CLASS, 0, ImmutableTypeReference("Ljava/lang/System;")))
        val guarded = random.nextInt(3) == 0
        if (guarded) body.out.addLabel("try")
        repeat(pieces) { body.piece() }
        calls.forEach(body::call)
        if (pieces == 0 && random.nextBoolean()) body.plain()
        if (guarded) {
            body.out.addInstruction(BuilderInstruction10x(Opcode.NOP))
            body.out.addLabel("tried")
        }
        body.out.addInstruction(BuilderInstruction10x(Opcode.RETURN_VOID))
        if (guarded) {
            body.out.addLabel("caught")
            body.out.addInstruction(BuilderInstruction11x(Opcode.MOVE_EXCEPTION, 1))
            body.out.addInstruction(BuilderInstruction10x(Opcode.RETURN_VOID))
            body.out.addCatch(ImmutableTypeReference("Ljava/io/IOException;"), body.out.getLabel("try"), body.out.getLabel("tried"), body.out.getLabel("caught"))
        }
        body.payloads()
        return ImmutableMethod(owner, name, parameters.map { ImmutableMethodParameter(it, null, null) }, result, access, null, null, body.out.methodImplementation)
    }

    /** Code of one method; registers from [locals] on are its parameters. */
    private inner class Body(val out: MethodImplementationBuilder, val locals: Int, val owner: String, val extends: Boolean) {
        private var labels = 0
        private val after = ArrayList<() -> Unit>()

        fun payloads() = after.forEach { it() }

        private fun register(): Int = random.nextInt(8)

        /** Something the rewrite has to change, or a relative of it that it has to leave. */
        fun piece() {
            if (random.nextInt(3) == 0) plain()
            when (random.nextInt(8)) {
                0, 1 -> string(path())
                2, 3 -> call(MOVED.random(random))
                4 -> call(STAYS.random(random))
                5 -> call(PlatformCall(listOf(owner, "Lcom/example/D0C0;", "Landroid/app/AlertDialog;", "Landroid/widget/Toast;").random(random), "show", emptyList(), "V", Opcode.INVOKE_VIRTUAL))
                6 -> allocate(DEX_LOADER)
                else -> allocate(listOf(REMOTE_VIEWS, MEMORY_LOADER, AUDIO_RECORD).random(random))
            }
            if (random.nextInt(3) == 0) plain()
        }

        private fun string(text: String, into: Int = register()) {
            val value = ImmutableStringReference(text)
            out.addInstruction(
                if (random.nextInt(4) == 0) BuilderInstruction31c(Opcode.CONST_STRING_JUMBO, into, value)
                else BuilderInstruction21c(Opcode.CONST_STRING, into, value),
            )
        }

        fun call(call: PlatformCall) {
            if (call.words <= 5 && random.nextBoolean()) {
                val r = List(5) { if (it < call.words) register() else 0 }
                out.addInstruction(BuilderInstruction35c(call.opcode, call.words, r[0], r[1], r[2], r[3], r[4], call.reference))
            } else {
                val start = random.nextInt((locals - call.words).coerceAtLeast(1))
                out.addInstruction(BuilderInstruction3rc(range(call.opcode), start, call.words, call.reference))
            }
            if (call.result.length > 1 && random.nextBoolean()) out.addInstruction(BuilderInstruction11x(Opcode.MOVE_RESULT_OBJECT, register()))
        }

        /** The constructor call on [receiver]; the range form needs its arguments behind it. */
        fun construct(type: String, parameters: List<String>, receiver: Int, range: Boolean) {
            val reference = ImmutableMethodReference(type, "<init>", parameters, "V")
            val words = 1 + parameters.size
            out.addInstruction(
                if (range) BuilderInstruction3rc(Opcode.INVOKE_DIRECT_RANGE, receiver, words, reference)
                else List(4) { if (it < parameters.size) 1 + it else 0 }.let { BuilderInstruction35c(Opcode.INVOKE_DIRECT, words, receiver, it[0], it[1], it[2], it[3], reference) },
            )
        }

        /** `new type(...)`, with what javac puts between the allocation and the constructor. */
        fun allocate(type: String, depth: Int = 0) {
            val parameters = when (type) {
                DEX_LOADER -> LOADER_PARAMETERS
                REMOTE_VIEWS -> listOf("Ljava/lang/String;", "I")
                AUDIO_RECORD -> List(5) { "I" }
                else -> listOf("Ljava/nio/ByteBuffer;", "Ljava/lang/ClassLoader;")
            }
            val made = 5 + depth
            out.addInstruction(BuilderInstruction21c(Opcode.NEW_INSTANCE, made, ImmutableTypeReference(type)))
            // The arguments sit in v1 to v4; the object must stay whole until its constructor.
            if (random.nextInt(3) == 0) string(path(), into = 1)
            if (depth == 0 && random.nextInt(4) == 0) allocate(DEX_LOADER, 1)
            var receiver = made
            if (random.nextInt(3) == 0) {
                // The object under another name: a second register, or one behind v15.
                receiver = if (locals > 9 && random.nextBoolean()) 7 + random.nextInt(locals - 7) else 7
                out.addInstruction(
                    if (receiver > 15 || random.nextBoolean()) BuilderInstruction22x(Opcode.MOVE_OBJECT_FROM16, receiver, made)
                    else BuilderInstruction12x(Opcode.MOVE_OBJECT, receiver, made),
                )
            }
            if (leaves && random.nextBoolean()) leave(if (random.nextBoolean()) receiver.coerceAtMost(15) else 0) else if (random.nextInt(3) == 0) either()
            val range = receiver > 15 || parameters.size > 4 || random.nextInt(3) == 0
            if (range && receiver + parameters.size >= locals) {
                out.addInstruction(BuilderInstruction22x(Opcode.MOVE_OBJECT_FROM16, 0, receiver))
                receiver = 0
            }
            construct(type, parameters, receiver, range)
            if (type == MEMORY_LOADER && random.nextInt(3) == 0) {
                // Kept in a field of the platform's own final type.
                out.addInstruction(BuilderInstruction21c(Opcode.SPUT_OBJECT, 1, ImmutableFieldReference("Lcom/example/Holder;", "loader", MEMORY_LOADER)))
            }
        }

        /** An argument that ends the method: `x ?: return` or `x ?: throw e`, with [scratch] used on the way out. */
        private fun leave(scratch: Int) {
            val on = "l${labels++}"
            out.addInstruction(BuilderInstruction21t(Opcode.IF_NEZ, 4, out.getLabel(on)))
            when (random.nextInt(4)) {
                0 -> Unit
                // In a class that extends the loader the moved object could be its own `this`: left out there.
                1 -> if (!extends) out.addInstruction(BuilderInstruction22x(Opcode.MOVE_OBJECT_FROM16, scratch, 3))
                else -> out.addInstruction(BuilderInstruction11n(Opcode.CONST_4, scratch, 0))
            }
            out.addInstruction(if (random.nextBoolean()) BuilderInstruction10x(Opcode.RETURN_VOID) else BuilderInstruction11x(Opcode.THROW, 3))
            out.addLabel(on)
        }

        /** An argument picked by a condition. */
        private fun either() {
            val other = "l${labels++}"
            val end = "l${labels++}"
            out.addInstruction(BuilderInstruction21t(Opcode.IF_EQZ, 4, out.getLabel(other)))
            out.addInstruction(BuilderInstruction11n(Opcode.CONST_4, 1, 1))
            out.addInstruction(BuilderInstruction10t(Opcode.GOTO, out.getLabel(end)))
            out.addLabel(other)
            string(path(), into = 1)
            out.addLabel(end)
        }

        /** Code with nothing to change. */
        fun plain() {
            val a = register()
            when (random.nextInt(if (version >= 38) 9 else 8)) {
                0 -> out.addInstruction(BuilderInstruction11n(Opcode.CONST_4, a, random.nextInt(-8, 8)))
                1 -> out.addInstruction(BuilderInstruction51l(Opcode.CONST_WIDE, a, random.nextLong()))
                2 -> out.addInstruction(BuilderInstruction23x(Opcode.ADD_INT, a, register(), register()))
                3 -> string(random.text(8))
                4 -> {
                    out.addLineNumber(1 + random.nextInt(500))
                    if (random.nextBoolean()) out.addStartLocal(a, ImmutableStringReference("x"), ImmutableTypeReference("I"), null)
                    out.addInstruction(BuilderInstruction10x(Opcode.NOP))
                    if (random.nextBoolean()) out.addEndLocal(a)
                }
                5 -> either()
                6 -> {
                    val table = "p${labels++}"
                    val targets = List(1 + random.nextInt(3)) { "l${labels++}" }
                    out.addInstruction(BuilderInstruction31t(if (targets.size == 2) Opcode.SPARSE_SWITCH else Opcode.PACKED_SWITCH, a, out.getLabel(table)))
                    for (target in targets) {
                        out.addInstruction(BuilderInstruction11n(Opcode.CONST_4, a, 1))
                        out.addLabel(target)
                    }
                    out.addInstruction(BuilderInstruction10x(Opcode.NOP))
                    after += {
                        out.addLabel(table)
                        out.addInstruction(
                            if (targets.size == 2) BuilderSparseSwitchPayload(targets.mapIndexed { i, it -> SwitchLabelElement(i * 100 - 5, out.getLabel(it)) })
                            else BuilderPackedSwitchPayload(random.nextInt(-3, 3), targets.map(out::getLabel)),
                        )
                    }
                }
                7 -> {
                    val table = "p${labels++}"
                    out.addInstruction(BuilderInstruction31t(Opcode.FILL_ARRAY_DATA, a, out.getLabel(table)))
                    val numbers = List<Number>(1 + random.nextInt(5)) { random.nextInt(100).toShort() }
                    after += {
                        out.addLabel(table)
                        out.addInstruction(BuilderArrayPayload(2, numbers))
                    }
                }
                else -> out.addInstruction(
                    BuilderInstruction45cc(
                        Opcode.INVOKE_POLYMORPHIC, 2, a, register(), 0, 0, 0,
                        ImmutableMethodReference("Ljava/lang/invoke/MethodHandle;", "invokeExact", listOf("[Ljava/lang/Object;"), "Ljava/lang/Object;"),
                        ImmutableMethodProtoReference(listOf("I"), "V"),
                    ),
                )
            }
        }
    }

    companion object {
        const val GUEST = "com.example.guest"
        const val DEX_LOADER = "Ldalvik/system/DexClassLoader;"
        const val MEMORY_LOADER = "Ldalvik/system/InMemoryDexClassLoader;"
        const val REMOTE_VIEWS = "Landroid/widget/RemoteViews;"
        const val AUDIO_RECORD = "Landroid/media/AudioRecord;"
        private const val STRING = "Ljava/lang/String;"
        val LOADER_PARAMETERS = listOf(STRING, STRING, STRING, "Ljava/lang/ClassLoader;")

        // `opcode.name` is dexlib2's own field, "invoke-static"; the constant is called INVOKE_STATIC.
        fun range(opcode: Opcode): Opcode = Opcode.valueOf((opcode as Enum<*>).name + "_RANGE")

        fun plain(opcode: Opcode): Opcode = Opcode.valueOf((opcode as Enum<*>).name.removeSuffix("_RANGE"))

        fun classes(file: File): List<ClassDef> = DexFileFactory.loadDexFile(file, null as Opcodes?).classes.toList()

        private fun call(owner: String, name: String, result: String, opcode: Opcode, vararg parameters: String) =
            PlatformCall(owner, name, parameters.toList(), result, opcode)

        private const val PENDING = "Landroid/app/PendingIntent;"
        private const val ACCOUNT = "Landroid/accounts/Account;"

        /** Platform calls whose answer belongs to the container, from the commit that moved each. */
        val MOVED: List<PlatformCall> = Opcode.INVOKE_VIRTUAL.let { virtual ->
            val static = Opcode.INVOKE_STATIC
            listOf(
                call(PENDING, "getActivity", PENDING, static, "Landroid/content/Context;", "I", "Landroid/content/Intent;", "I"),
                call(PENDING, "getBroadcast", PENDING, static, "Landroid/content/Context;", "I", "Landroid/content/Intent;", "I"),
                call("Landroid/os/Environment;", "getExternalStorageDirectory", "Ljava/io/File;", static),
                call("Landroid/os/Environment;", "isExternalStorageManager", "Z", static, "Ljava/io/File;"),
                call("Landroid/widget/VideoView;", "setVideoPath", "V", virtual, STRING),
                call("Landroid/os/Process;", "killProcess", "V", static, "I"),
                call("Landroid/os/Process;", "is64Bit", "Z", static),
                call("Ljava/lang/System;", "exit", "V", static, "I"),
                call("Ljava/lang/System;", "getenv", STRING, static, STRING),
                call("Ljava/lang/System;", "load", "V", static, STRING),
                call("Ljava/lang/Runtime;", "halt", "V", virtual, "I"),
                call("Ljava/lang/Runtime;", "load", "V", virtual, STRING),
                call("Landroid/app/ActivityManager;", "getRunningAppProcesses", "Ljava/util/List;", virtual),
                call("Landroid/app/Application;", "getProcessName", STRING, static),
                call("Landroid/app/AlarmManager;", "cancel", "V", virtual, PENDING),
                call("Landroid/app/AlarmManager;", "setExact", "V", virtual, "I", "J", PENDING),
                call("Landroid/app/NotificationManager;", "notify", "V", virtual, STRING, "I", "Landroid/app/Notification;"),
                call("Landroid/app/NotificationManager;", "cancel", "V", virtual, STRING, "I"),
                call("Landroid/app/Notification\$Builder;", "setContent", "Landroid/app/Notification\$Builder;", virtual, REMOTE_VIEWS),
                call("Landroid/app/Notification\$Builder;", "setCustomHeadsUpContentView", "Landroid/app/Notification\$Builder;", virtual, REMOTE_VIEWS),
                call("Landroid/location/Geocoder;", "getFromLocation", "Ljava/util/List;", virtual, "D", "D", "I"),
                call("Landroid/content/pm/ShortcutManager;", "removeAllDynamicShortcuts", "V", virtual),
                call("Landroid/accounts/AccountManager;", "getAccounts", "[$ACCOUNT", virtual),
                call("Landroid/accounts/AccountManager;", "setPassword", "V", virtual, ACCOUNT, STRING),
                call("Landroid/webkit/WebChromeClient;", "onConsoleMessage", "Z", Opcode.INVOKE_SUPER, "Landroid/webkit/ConsoleMessage;"),
                call("Ljava/lang/Class;", "getDeclaredField", "Ljava/lang/reflect/Field;", virtual, STRING),
                call("Landroid/os/UserManager;", "getApplicationRestrictions", "Landroid/os/Bundle;", virtual, STRING),
                call("Landroid/content/RestrictionsManager;", "getManifestRestrictions", "Ljava/util/List;", virtual, STRING),
                call("Ljava/net/URL;", "openConnection", "Ljava/net/URLConnection;", virtual),
                call("Ldalvik/system/DexFile;", "loadClass", "Ljava/lang/Class;", virtual, STRING, "Ljava/lang/ClassLoader;"),
            )
        }

        /** Their neighbours, which the platform answers. */
        val STAYS: List<PlatformCall> = listOf(
            call("Ljava/lang/System;", "getenv", "Ljava/util/Map;", Opcode.INVOKE_STATIC),
            call("Ljava/lang/System;", "loadLibrary", "V", Opcode.INVOKE_STATIC, STRING),
            call("Ljava/lang/Runtime;", "exit", "V", Opcode.INVOKE_SUPER, "I"),
            call("Landroid/widget/VideoView;", "setVideoPath", "V", Opcode.INVOKE_SUPER, STRING),
            call("Landroid/webkit/WebChromeClient;", "onConsoleMessage", "Z", Opcode.INVOKE_VIRTUAL, "Landroid/webkit/ConsoleMessage;"),
            call("Ljava/net/URL;", "openConnection", "Ljava/net/URLConnection;", Opcode.INVOKE_VIRTUAL, "Ljava/net/Proxy;"),
            call("Landroid/app/NotificationManager;", "cancelAll", "V", Opcode.INVOKE_VIRTUAL),
            call("Lcom/example/Other;", "exit", "V", Opcode.INVOKE_STATIC, "I"),
        )
    }
}

/** A class as text, one fact a line. Places are instruction numbers, so two files of other layouts compare. */
internal object DexText {
    /** What the rewrite is expected to have done to the class. */
    class Moves(val guest: MadeGuest, private val parents: Map<String, String?>) {
        /** The framework type `type` descends from, by the archive's own classes first. */
        fun shown(type: String): String? {
            var current: String? = type
            repeat(20) {
                val name = current ?: return null
                if (name == "Landroid/app/Dialog;" || name == "Landroid/widget/Toast;") return name
                if (name == "Landroid/app/AlertDialog;") return "Landroid/app/Dialog;"
                current = parents[name]
            }
            return null
        }
    }

    private val SUBSTITUTES = mapOf(
        MadeDex.DEX_LOADER to "Ldev/armbat/GuestDexClassLoader;",
        MadeDex.MEMORY_LOADER to "Ldev/armbat/GuestInMemoryDexClassLoader;",
        MadeDex.REMOTE_VIEWS to "Ldev/armbat/GuestRemoteViews;",
        MadeDex.AUDIO_RECORD to "Ldev/armbat/GuestMicrophone;",
    )

    fun of(type: ClassDef, moves: Moves? = null): List<String> {
        val lines = arrayListOf("${type.accessFlags} ${type.type} : ${type.superclass} ${type.interfaces} ${type.sourceFile} ${marks(type.annotations)}")
        // A class that keeps the loader in a field of the platform's type keeps the platform's loader.
        val typed = type.methods.any { method ->
            (method.implementation?.instructions ?: emptyList()).any { ((it as? ReferenceInstruction)?.reference as? FieldReference)?.type == MadeDex.MEMORY_LOADER }
        }
        for (field in type.fields) {
            val value = field.initialValue
            val first = if (moves != null && value is StringEncodedValue) quoted(moves.guest.place(value.value)) else value?.let(::value)
            lines += "field ${field.accessFlags} ${field.name} ${field.type} $first ${marks(field.annotations)}"
        }
        for (method in type.methods) {
            lines += "method ${method.accessFlags} ${method.name}(${method.parameters.joinToString("") { it.type }})${method.returnType} ${marks(method.annotations)}"
            method.implementation?.let { code(it, moves, typed, lines) }
        }
        return lines
    }

    private fun code(code: MethodImplementation, moves: Moves?, typed: Boolean, lines: MutableList<String>) {
        val all = code.instructions.toList()
        val places = IntArray(all.size + 1)
        all.forEachIndexed { index, it -> places[index + 1] = places[index] + it.codeUnits }
        val at = places.withIndex().associate { (index, place) -> place to index }
        val objects = if (moves != null) allocations(code) else emptyMap()
        lines += " registers ${code.registerCount}"
        all.forEachIndexed { index, instruction ->
            val line = StringBuilder(" $index ")
            val (opcode, reference) = expected(index, instruction, moves, typed, objects)
            line.append(opcode)
            when (instruction) {
                is FiveRegisterInstruction -> line.append(
                    listOf(instruction.registerC, instruction.registerD, instruction.registerE, instruction.registerF, instruction.registerG).take(instruction.registerCount),
                )
                is RegisterRangeInstruction -> line.append(" v${instruction.startRegister}+${instruction.registerCount}")
                is ThreeRegisterInstruction -> line.append(" v${instruction.registerA} v${instruction.registerB} v${instruction.registerC}")
                is TwoRegisterInstruction -> line.append(" v${instruction.registerA} v${instruction.registerB}")
                is OneRegisterInstruction -> line.append(" v${instruction.registerA}")
            }
            if (instruction is WideLiteralInstruction) line.append(" #${instruction.wideLiteral}")
            if (reference != null) line.append(" $reference")
            if (instruction is DualReferenceInstruction) line.append(" ${name(instruction.reference2)}")
            if (instruction is OffsetInstruction) line.append(" ->${at[places[index] + instruction.codeOffset]}")
            if (instruction is ArrayPayload) line.append(" ${instruction.elementWidth} ${instruction.arrayElements}")
            if (instruction is SwitchPayload) {
                val from = all.indices.first { (all[it] as? OffsetInstruction)?.let { o -> places[it] + o.codeOffset } == places[index] }
                line.append(instruction.switchElements.joinToString { "${it.key}->${at[places[from] + it.offset]}" })
            }
            lines += line.toString()
        }
        for (block in code.tryBlocks) {
            lines += " try ${at[block.startCodeAddress]}..${at[block.startCodeAddress + block.codeUnitCount]} " +
                block.exceptionHandlers.joinToString { "${it.exceptionType}->${at[it.handlerCodeAddress]}" }
        }
        for (item in code.debugItems) {
            lines += " debug ${at[item.codeAddress]} " + when (item) {
                is LineNumber -> "line ${item.lineNumber}"
                is StartLocal -> "local v${item.register} ${item.name} ${item.type}"
                is EndLocal -> "end v${item.register}"
                else -> "${item.debugItemType}"
            }
        }
    }

    /** The opcode and what it names, after the rewrite when [moves] is given. */
    private fun expected(index: Int, instruction: Instruction, moves: Moves?, typed: Boolean, objects: Map<Int, String>): Pair<Opcode, String?> {
        val opcode = instruction.opcode
        val reference = (instruction as? ReferenceInstruction)?.reference ?: return opcode to null
        if (moves == null) {
            val helper = opcode == Opcode.INVOKE_STATIC || opcode == Opcode.INVOKE_STATIC_RANGE
            return opcode to name(reference).let { if (helper) it.replace(HELPER, "Ldev/armbat/*;->") else it }
        }
        fun built(type: String?) = SUBSTITUTES[type]?.takeIf { type != MadeDex.MEMORY_LOADER || !typed }
        when (reference) {
            is StringReference -> return opcode to quoted(moves.guest.place(reference.string))
            is TypeReference -> if (opcode == Opcode.NEW_INSTANCE) return opcode to (built(reference.type) ?: reference.type)
            is MethodReference -> {
                val signature = "(${reference.parameterTypes.joinToString("")})${reference.returnType}"
                if (reference.name == "<init>") return opcode to (built(objects[index]) ?: reference.definingClass) + "-><init>$signature"
                val simple = MadeDex.plain(opcode)
                val known = MadeDex.MOVED.any { it.opcode == simple && it.reference == reference }
                val shown = if (reference.name == "show" && simple == Opcode.INVOKE_VIRTUAL) moves.shown(reference.definingClass) else null
                if (known || shown != null) {
                    val receiver = if (simple == Opcode.INVOKE_STATIC) "" else shown ?: reference.definingClass
                    val static = if (simple == opcode) Opcode.INVOKE_STATIC else Opcode.INVOKE_STATIC_RANGE
                    return static to "Ldev/armbat/*;->${reference.name}($receiver${reference.parameterTypes.joinToString("")})${reference.returnType}"
                }
            }
        }
        return opcode to name(reference)
    }

    private val HELPER = Regex("^Ldev/armbat/\\w+;->")

    /** Which class each constructor call builds, for an object the method made itself, along every path of the code. */
    private fun allocations(code: MethodImplementation): Map<Int, String> {
        val all = code.instructions.toList()
        val places = IntArray(all.size + 1)
        all.forEachIndexed { index, it -> places[index + 1] = places[index] + it.codeUnits }
        val at = places.withIndex().associate { (index, place) -> place to index }
        val states = arrayOfNulls<Map<Int, Int>>(all.size)
        val built = HashMap<Int, String>()
        val work = ArrayDeque<Int>()
        fun reach(index: Int, state: Map<Int, Int>) {
            val before = states.getOrNull(index)
            val merged = before?.filter { (register, from) -> state[register] == from } ?: state
            if (index < all.size && merged != before) {
                states[index] = merged
                work += index
            }
        }
        reach(0, emptyMap())
        while (work.isNotEmpty()) {
            val index = work.removeFirst()
            val instruction = all[index]
            val state = states[index]!!
            for (block in code.tryBlocks) {
                if (places[index] >= block.startCodeAddress && places[index] < block.startCodeAddress + block.codeUnitCount) {
                    block.exceptionHandlers.forEach { reach(at.getValue(it.handlerCodeAddress), state) }
                }
            }
            val next = state.toMutableMap()
            val reference = (instruction as? ReferenceInstruction)?.reference
            when (instruction.opcode) {
                Opcode.NEW_INSTANCE -> next[(instruction as OneRegisterInstruction).registerA] = index
                Opcode.MOVE_OBJECT, Opcode.MOVE_OBJECT_FROM16, Opcode.MOVE_OBJECT_16 -> {
                    instruction as TwoRegisterInstruction
                    val from = state[instruction.registerB]
                    if (from == null) next -= instruction.registerA else next[instruction.registerA] = from
                }
                Opcode.INVOKE_DIRECT, Opcode.INVOKE_DIRECT_RANGE -> if ((reference as MethodReference).name == "<init>") {
                    val receiver = if (instruction is FiveRegisterInstruction) instruction.registerC else (instruction as RegisterRangeInstruction).startRegister
                    val from = state[receiver]
                    if (from != null) {
                        built[index] = ((all[from] as ReferenceInstruction).reference as TypeReference).type
                        next.values.removeAll { it == from }
                    }
                }
                else -> if (instruction.opcode.setsRegister()) {
                    next -= (instruction as OneRegisterInstruction).registerA
                    if (instruction.opcode.setsWideRegister()) next -= instruction.registerA + 1
                }
            }
            if (instruction is OffsetInstruction && instruction.opcode != Opcode.FILL_ARRAY_DATA) {
                val target = at.getValue(places[index] + instruction.codeOffset)
                val payload = all[target]
                if (payload is SwitchPayload) payload.switchElements.forEach { reach(at.getValue(places[index] + it.offset), next) } else reach(target, next)
            }
            if (instruction.opcode.canContinue()) reach(index + 1, next)
        }
        return built
    }

    private fun name(reference: Reference): String = when (reference) {
        is StringReference -> quoted(reference.string)
        is TypeReference -> reference.type
        is FieldReference -> "${reference.definingClass}->${reference.name}:${reference.type}"
        is MethodReference -> "${reference.definingClass}->${reference.name}(${reference.parameterTypes.joinToString("")})${reference.returnType}"
        is MethodProtoReference -> "(${reference.parameterTypes.joinToString("")})${reference.returnType}"
        else -> reference.toString()
    }

    private fun quoted(text: String) = "\"" + text.map { if (it.code in 32..126) "$it" else "\\u%04x".format(it.code) }.joinToString("") + "\""

    private fun value(value: EncodedValue): String = when (value) {
        is StringEncodedValue -> quoted(value.value)
        is IntEncodedValue -> "${value.value}"
        is ArrayEncodedValue -> value.value.joinToString(prefix = "[", postfix = "]", transform = ::value)
        else -> "$value"
    }

    private fun marks(annotations: Set<Annotation>): String =
        annotations.map { "@${it.visibility}${it.type}${it.elements.map { e -> e.name + "=" + value(e.value) }.sorted()}" }.sorted().joinToString()
}

/** The rules of the dex format a loader checks before it reads any code, from the format's documentation. */
internal object DexCheck {
    fun problem(bytes: ByteArray): String? = runCatching { Reader(bytes).check() }.getOrElse { "$it" }

    private class Reader(private val bytes: ByteArray) {
        private fun u1(at: Int) = bytes[at].toInt() and 0xff
        private fun u2(at: Int) = u1(at) or (u1(at + 1) shl 8)
        private fun u4(at: Int) = u2(at) or (u2(at + 2) shl 16)

        private inner class Table(header: Int, val width: Int) {
            val size = u4(header)
            val start = u4(header + 4)
            operator fun get(index: Int): Int = start + index * width.also { check(index in 0 until size) { "index $index of $size" } }
        }

        fun check(): String? {
            if (bytes.size < 0x70 || String(bytes, 0, 4, Charsets.ISO_8859_1) != "dex\n" || u1(7) != 0) return "no dex header"
            if (u4(0x20) != bytes.size) return "size ${u4(0x20)}, ${bytes.size} bytes"
            if (u4(0x24) != 0x70 || u4(0x28) != 0x12345678) return "header"
            if (Adler32().apply { update(bytes, 12, bytes.size - 12) }.value.toInt() != u4(8)) return "checksum"
            val signature = MessageDigest.getInstance("SHA-1").apply { update(bytes, 32, bytes.size - 32) }.digest()
            if (!signature.contentEquals(bytes.copyOfRange(12, 32))) return "signature"
            val strings = Table(0x38, 4)
            val types = Table(0x40, 4)
            val protos = Table(0x48, 12)
            val fields = Table(0x50, 8)
            val methods = Table(0x58, 8)
            val classes = Table(0x60, 32)
            val texts = List(strings.size) { text(u4(strings[it])) }
            rising(texts, "strings") { a, b -> a.compareTo(b) }?.let { return it }
            rising(List(types.size) { u4(types[it]) }, "types") { a, b -> a.compareTo(b) }?.let { return it }
            val numbers = Comparator<List<Int>> { a, b ->
                a.zip(b).map { (x, y) -> x.compareTo(y) }.firstOrNull { it != 0 } ?: a.size.compareTo(b.size)
            }
            rising(List(protos.size) { listOf(u4(protos[it] + 4)) + list(u4(protos[it] + 8)) }, "protos", numbers::compare)?.let { return it }
            rising(List(fields.size) { listOf(u2(fields[it]), u4(fields[it] + 4), u2(fields[it] + 2)) }, "fields", numbers::compare)?.let { return it }
            rising(List(methods.size) { listOf(u2(methods[it]), u4(methods[it] + 4), u2(methods[it] + 2)) }, "methods", numbers::compare)?.let { return it }
            val own = List(classes.size) { u4(classes[it]) }
            if (own.toSet().size != own.size) return "a class twice"
            own.forEachIndexed { index, _ ->
                val needs = listOf(u4(classes[index] + 8)) + list(u4(classes[index] + 12))
                if (needs.any { own.indexOf(it) > index }) return "class $index before what it extends"
            }
            return map(mapOf(1 to strings, 2 to types, 3 to protos, 4 to fields, 5 to methods, 6 to classes))
        }

        private fun map(tables: Map<Int, Table>): String? {
            val at = u4(0x34)
            val seen = HashMap<Int, Pair<Int, Int>>()
            var last = -1
            repeat(u4(at)) {
                val item = at + 4 + it * 12
                val kind = u2(item)
                val offset = u4(item + 8)
                if (offset <= last || offset >= bytes.size) return "map item $kind at $offset after $last"
                last = offset
                if (seen.put(kind, u4(item + 4) to offset) != null) return "map item $kind twice"
            }
            if (seen[0] != (1 to 0) || seen[0x1000] != (1 to at)) return "map without the header or itself"
            for ((kind, table) in tables) {
                if ((seen[kind] ?: (0 to 0)) != (table.size to if (table.size == 0) 0 else table.start)) return "map item $kind is ${seen[kind]}"
            }
            return null
        }

        private fun <T> rising(all: List<T>, what: String, compare: (T, T) -> Int): String? =
            if (all.zipWithNext().all { (a, b) -> compare(a, b) < 0 }) null else "$what not in order"

        private fun list(at: Int): List<Int> = if (at == 0) emptyList() else List(u4(at)) { u2(at + 4 + it * 2) }

        /** MUTF-8, which holds a zero as two bytes and every half of a surrogate pair by itself. */
        private fun text(start: Int): String {
            var at = start
            var length = 0
            var shift = 0
            do {
                val byte = u1(at++)
                length = length or ((byte and 0x7f) shl shift)
                shift += 7
            } while (byte and 0x80 != 0)
            val out = StringBuilder()
            while (u1(at) != 0) {
                val first = u1(at)
                val more = if (first < 0x80) 0 else if (first < 0xe0) 1 else 2
                var value = if (more == 0) first else first and (0x3f shr more)
                for (i in 1..more) value = (value shl 6) or (u1(at + i) and 0x3f)
                out.append(value.toChar())
                at += 1 + more
            }
            check(out.length == length) { "a string of ${out.length} says $length" }
            return out.toString()
        }
    }
}
