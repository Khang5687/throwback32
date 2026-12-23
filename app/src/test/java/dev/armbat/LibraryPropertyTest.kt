// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.res.Configuration
import java.io.File
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment

/** The games on disk, and what of them the list, the resources and the native loader see: a base and all its splits. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class LibraryPropertyTest {
    private val app: Application = RuntimeEnvironment.getApplication()

    /**
     * Between other files, broken APKs and an import cut off half way: one
     * entry a game, its newest file, with the libraries and size of its splits
     * too; deleting one takes its files and no other.
     */
    @Test
    fun theListIsWhatIsOnTheDisk() = forAll(cases = 100) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            val root = File(external, "armbat").apply { mkdirs() }
            val games = List(random.nextInt(5)) { index ->
                val name = listOf("com.a", "com.a.b", "org.c").random(random)
                Installed(random, File(root, "$name-$index.0.${listOf("apk", "APK").random(random)}"), name, "$index.0")
                    .also { it.file.setLastModified(1_000_000_000_000 + (random.nextInt(1000) * 10 + index) * 1000L) }
            }
            for (game in games) {
                // Robolectric's package manager reads no files; this one only has to know them.
                val info = PackageInfo().apply {
                    packageName = game.name
                    versionName = game.version
                    applicationInfo = ApplicationInfo().apply { packageName = game.name }
                }
                shadowOf(app.packageManager).setPackageArchiveInfo(game.file.path, info)
            }
            File(root, "notes.txt").writeText("mine")
            if (random.nextBoolean()) File(root, "broken.apk").writeBytes(random.bytes(500))
            if (random.nextBoolean()) File(root, "folder.apk").mkdirs()
            if (random.nextBoolean()) {
                File(root, "${GameImport.STAGING}/com.a").mkdirs()
                File(root, "${GameImport.STAGING}/com.a/base.apk").writeBytes(games.firstOrNull()?.file?.readBytes() ?: byteArrayOf(1))
            }

            val library = Library(app)
            var left = games.sortedByDescending { it.file.lastModified() }
            while (true) {
                val shown = left.distinctBy { it.name }
                val read = library.read()
                assertEquals(shown.map { it.file.path to it.version }, read.map { it.path to it.version })
                for ((game, entry) in shown.zip(read)) {
                    assertEquals(game.name, entry.packageName)
                    assertEquals(game.libraries("armeabi-v7a").sorted(), entry.arm32.sorted())
                    assertEquals(game.libraries("arm64-v8a").sorted(), entry.arm64.sorted())
                    assertEquals(game.all.sumOf { it.length() }, entry.sizeBytes)
                }
                assertFalse(File(root, GameImport.STAGING).exists())
                val gone = read.randomOrNull(random) ?: break
                val before = files(root)
                library.delete(gone)
                val game = left.first { it.file.path == gone.path }
                assertEquals(before - game.all.map { it.relativeTo(root).path }.toSet(), files(root))
                assertFalse(ApkSplits.directory(gone.path).exists())
                left = left - game
            }
        }
    }

    /** PlayCore looks a split up by halving splitNames, and pairs it with the path at the same place. */
    @Test
    fun everySplitIsFoundByHalving() = forAll { random ->
        inFolder { folder ->
            val base = File(folder, "com.a-1.0.apk")
            val names = List(random.nextInt(6)) { "abc" + listOf("", "-x", ".d", "_x", "+", " 2", "D").random(random) + listOf("", ".apk", "-").random(random) }.distinct()
            val splits = File(folder, "com.a-1.0.splits")
            if (names.isNotEmpty()) splits.mkdirs()
            for (name in names) File(splits, "$name.apk").writeText(name)
            if (names.isNotEmpty()) File(splits, "readme.txt").writeText("no split")

            // As a copy of the container's own: its splits must not stay.
            val info = ApplicationInfo().apply {
                splitNames = arrayOf("config.ours")
                splitSourceDirs = arrayOf("/ours")
                splitPublicSourceDirs = arrayOf("/ours")
            }
            ApkSplits.applyTo(info, base.path)
            assertEquals(names.size, info.splitNames?.size ?: 0)
            assertEquals(names.size, info.splitSourceDirs?.size ?: 0)
            for (name in names) {
                val at = java.util.Arrays.binarySearch(info.splitNames!!, name)
                assertTrue("$name not in ${info.splitNames!!.toList()}", at >= 0)
                assertEquals(name, File(info.splitSourceDirs!![at]).readText())
                assertEquals(name, File(info.splitPublicSourceDirs!![at]).readText())
            }
            if (names.isEmpty()) assertNull(info.splitPublicSourceDirs)
            assertEquals(listOf(base.path) + info.splitSourceDirs.orEmpty(), ApkSplits.all(base.path))
        }
    }

    /**
     * Texts and assets of a game are found in whichever of its APKs they are;
     * WebView's, numbered 0x7f like the game's own, come beside them and never
     * in their place.
     */
    @Test
    fun everyResourceOfEveryApkIsFound() = forAll(cases = 100) { random ->
        inFolder { folder ->
            val count = random.nextInt(1, 6)
            val base = File(folder, "com.a-1.0.apk")
            val apks = listOf(base) + List(random.nextInt(3)) { File(folder, "com.a-1.0.splits/config.$it.apk") }
            val homes = List(count) { apks.random(random) }
            for (apk in apks) {
                apk.parentFile!!.mkdirs()
                val texts = List(count) { if (homes[it] == apk) "game $it" else null }
                apk.writeBytes(apk("com.a", "1.0", texts, texts.filterNotNull().map { Packed("assets/$it", it.toByteArray()) }))
            }
            val webView = File(folder, "webview.apk")
            webView.writeBytes(
                apk("com.webview", "1", List(count) { "webview $it" }, List(count) { Packed("assets/${listOf("game", "webview").random(random)} $it", byteArrayOf(1)) }.distinctBy { it.name }),
            )

            val resources = ApkResources.of(app, base.path, libraryPaths = listOf(webView.path).filter { random.nextBoolean() })!!
            // From a copy: Robolectric keeps one table a path, however it was loaded.
            val process = ApkResources.processAssets(base.path, listOf(webView.copyTo(File(folder, "copy.apk")).path))!!
            repeat(count) { index ->
                assertEquals("alone or not", "game $index", resources.getString(0x7f010000 + index))
                assertEquals("game $index", process.open("game $index").use { it.readBytes().decodeToString() })
            }
            val withLibrary = ApkResources.of(app, base.path, libraryPaths = listOf(webView.path))!!
            repeat(count) { index ->
                assertEquals("beside WebView", "game $index", withLibrary.getString(0x7f010000 + index))
                assertEquals("webview $index", withLibrary.getString(0x02010000 + index))
            }
        }
    }

    /** A game sees the screen it draws on in every number it can ask for, never the phone's panel; an override comes last. */
    @Test
    fun everyMeasureIsOfTheGamesScreen() = inFolder { folder ->
        val base = File(folder, "com.a-1.0.apk").apply { writeBytes(apk("com.a", "1.0", listOf("game"), emptyList())) }
        forAll(cases = 200) { random ->
            val screen = ApkResources.Screen(random.nextInt(240, 4000), random.nextInt(240, 4000), listOf(120, 160, 240, 320, 420, 480, 640).random(random))
            val override = if (random.nextInt(3) > 0) null else Configuration().apply { orientation = random.nextInt(1, 3); fontScale = 1.3f }
            val resources = ApkResources.of(app, base.path, screen, override = override)!!
            val metrics = resources.displayMetrics
            assertEquals(screen, ApkResources.Screen(metrics.widthPixels, metrics.heightPixels, metrics.densityDpi))
            assertEquals(metrics.densityDpi / 160f, metrics.density)
            val configuration = resources.configuration
            assertEquals(screen.width / metrics.density, configuration.screenWidthDp.toFloat(), 1f)
            assertEquals(screen.height / metrics.density, configuration.screenHeightDp.toFloat(), 1f)
            assertEquals(minOf(screen.width, screen.height) / metrics.density, configuration.smallestScreenWidthDp.toFloat(), 1f)
            val wide = if (screen.width > screen.height) Configuration.ORIENTATION_LANDSCAPE else Configuration.ORIENTATION_PORTRAIT
            assertEquals(override?.orientation ?: wide, configuration.orientation)
            if (override != null) assertEquals(1.3f, configuration.fontScale)
        }
    }

    /**
     * The guest's libraries are those of the one ABI a phone would pick, over
     * the base and all splits; an empty one is a placeholder: it has a stand-in,
     * but a file of its name is not the archive's (ScummVM).
     */
    @Test
    fun theLibrariesAreOfOneAbiAndNotEmpty() = inFolder { folder ->
        val container = File(folder, "container.apk")
        container.writeBytes(packed(listOf(Packed("lib/arm64-v8a/libguestsdk.so", "stand-in".toByteArray()))))
        val context = object : ContextWrapper(app) {
            override fun getApplicationInfo() = ApplicationInfo().apply { sourceDir = container.path }
            override fun getCodeCacheDir() = File(folder, "cache")
            override fun getFilesDir() = File(folder, "files")
        }
        try {
            forAll(cases = 200) { random -> theLibraries(random, folder, context) }
        } finally {
            GuestLibraries.archive = emptySet()
        }
    }

    private fun theLibraries(random: Random, folder: File, context: Context) {
        val base = File(folder, "game.apk")
        val splits = ApkSplits.directory(base.path).apply { deleteRecursively() }
        val abis = listOf("armeabi-v7a", "armeabi", "arm64-v8a", "x86").filter { random.nextBoolean() }
        val libraries = ArrayList<Triple<String, String, Int>>()
        for (apk in listOf(base) + List(random.nextInt(3)) { File(splits, "s$it.apk") }) {
            val here = abis.flatMap { abi -> List(random.nextInt(3)) { Triple(abi, "lib${random.nextInt(100)}-${apk.name}.so", listOf(0, 9).random(random)) } }
                .distinctBy { it.first to it.second }
            apk.parentFile!!.mkdirs()
            apk.writeBytes(packed(here.map { (abi, name, size) -> Packed("lib/$abi/$name", ByteArray(size), random.nextBoolean()) } + Packed("lib/armeabi-v7a/notes.txt", ByteArray(1))))
            libraries += here
        }
        val picked = libraries.filter { it.first == "armeabi-v7a" }.ifEmpty { libraries.filter { it.first == "armeabi" } }

        val made = GuestLauncher.nativeLibraries(context, base.path)
        if (picked.isEmpty()) {
            assertNull(made)
            return
        }
        assertEquals(picked.map { it.second }.toSet(), File(made!!).list()!!.toSet())
        assertEquals(picked.filter { it.third > 0 }.map { it.second }.toSet(), GuestLibraries.archive)
    }

    /** A game in the library, with 32-bit libraries in the base or in any split. */
    private class Installed(random: Random, val file: File, val name: String, val version: String) {
        private val held = ArrayList<Pair<String, String>>()
        val all: List<File> = listOf(file) + List(random.nextInt(3)) { File(ApkSplits.directory(file.path), "config.$it.apk") }

        init {
            for (apk in all) {
                val here = List(random.nextInt(3)) { listOf("armeabi-v7a", "arm64-v8a", "x86").random(random) to "lib${apk.name.length}_$it.so" }
                held += here
                apk.parentFile!!.mkdirs()
                apk.writeBytes(apk(name, version, emptyList(), here.map { (abi, library) -> Packed("lib/$abi/$library", ByteArray(20), true) }))
            }
        }

        fun libraries(abi: String): List<String> = held.filter { it.first == abi }.map { it.second }
    }

    private fun files(root: File): Set<String> = root.walk().filter { it.isFile }.map { it.relativeTo(root).path }.toSet()

    internal companion object {
        /** An APK the platform's parser takes, with [texts] as strings 0x7f010000 and up; a null is in another APK. */
        fun apk(name: String, version: String, texts: List<String?>, entries: List<Packed>): ByteArray {
            val manifest = Tag(
                "manifest",
                listOf(Attr("package", name), android("versionCode", 1), android("versionName", version)),
                listOf(Tag("uses-sdk", listOf(android("minSdkVersion", 16), android("targetSdkVersion", 30))), Tag("application")),
            )
            val table = if (texts.isEmpty()) emptyList() else listOf(Packed("resources.arsc", table(name, texts)))
            return packed(listOf(Packed(ApkManifest.FILE, compiled(manifest))) + table + entries)
        }

        /** A resource table with one type, "string", in package 0x7f. */
        fun table(name: String, texts: List<String?>): ByteArray {
            val held = texts.filterNotNull()
            val offsets = Bytes()
            val values = Bytes()
            texts.forEachIndexed { index, text ->
                offsets.i32(if (text == null) -1 else values.size())
                if (text != null) values.i16(8).i16(0).i32(index).i16(8).i8(0).i8(3).i32(held.indexOf(text))
            }
            val types = encodedPool(listOf("string"), utf8 = false)
            val keys = encodedPool(texts.indices.map { "text$it" }, utf8 = true)
            val content = Bytes().apply {
                write(types)
                write(keys)
                chunk(0x0202, Bytes().i8(1).i8(0).i16(0).i32(texts.size).toByteArray(), ByteArray(4 * texts.size))
                val start = 8 + 12 + 64 + offsets.size()
                val header = Bytes().i8(1).i8(0).i16(0).i32(texts.size).i32(start).i32(64).apply { write(ByteArray(60)) }
                chunk(0x0201, header.toByteArray(), offsets.toByteArray() + values.toByteArray())
            }
            val header = Bytes().i32(0x7f)
            repeat(128) { header.i16(name.getOrNull(it)?.code ?: 0) }
            header.i32(288).i32(1).i32(288 + types.size).i32(texts.size).i32(0)
            val all = Bytes().apply {
                write(encodedPool(held, utf8 = true))
                chunk(0x0200, header.toByteArray(), content.toByteArray())
            }
            return Bytes().apply { chunk(0x0002, Bytes().i32(1).toByteArray(), all.toByteArray()) }.toByteArray()
        }
    }
}
