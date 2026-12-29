// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.app.AppOpsManager
import android.content.Context
import android.content.ContextWrapper
import android.content.res.Resources
import android.location.Geocoder
import android.net.Uri
import android.widget.VideoView
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment
import java.io.ByteArrayInputStream
import java.io.File
import java.io.InputStream
import java.nio.file.Files
import kotlin.random.Random

/** What the archive reads about its own process, its own folders and its own films. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestProcessPropertyTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val app = RuntimeEnvironment.getApplication()
    private val host = BuildConfig.APPLICATION_ID

    @After
    fun reset() {
        GuestProcess.guestPackage = ""
        GuestProcess.guestProcess = null
        GuestProcess.systemLibraries = null
        GuestPendingIntents.host = null
    }

    /** Asked for its own name, or for the list, the archive's process has one name, with nothing of the container in it; other processes keep theirs. */
    @Test
    fun aProcessHasOneName() = forAll(500) { random ->
        val manager = app.getSystemService(ActivityManager::class.java)
        val guest = listOf("com.example.game", "org.fennec").random(random)
        val slot = listOf(null, "$guest:tab0", "com.global").random(random)
        val suffix = listOf("", ":guest", ":slot1").random(random)
        GuestProcess.guestPackage = guest
        GuestProcess.guestProcess = slot
        fun process(number: Int, name: String) = ActivityManager.RunningAppProcessInfo(name, number, arrayOf(name.substringBefore(':')))
        // Near misses: a package that begins like the container's, and another process of the container.
        val others = listOf(process(70001, "$host.other"), process(70002, "$host:crash"), process(70003, "com.other"))
        val own = process(android.os.Process.myPid(), host + suffix)
        shadowOf(manager).setProcesses((others + own).shuffled(random))
        val found = GuestProcess.getRunningAppProcesses(manager)!!.associate { it.pid to it.processName }
        assertEquals(slot ?: (guest + suffix), found[android.os.Process.myPid()])
        assertEquals("$host.other", found[70001])
        assertEquals("$host:crash", found[70002])
        assertEquals("com.other", found[70003])
        val platform = android.app.Application.getProcessName()
        assertEquals(slot ?: if (platform == host) guest else platform, GuestProcess.getProcessName())
    }

    /** Of the environment only the library folder is the archive's own, and only once it is known. */
    @Test
    fun onlyTheLibraryPathIsOurs() = forAll(200) { random ->
        val libraries = listOf(null, "/data/user/0/x/sysroot").random(random)
        GuestProcess.systemLibraries = libraries
        val name = (System.getenv().keys + "LD_LIBRARY_PATH" + "NOT_SET").random(random)
        assertEquals(name, if (name == "LD_LIBRARY_PATH" && libraries != null) libraries else System.getenv(name), GuestProcess.getenv(name))
    }

    /** "Clear data" takes the game's private and external files; its expansion files, other games and whatever a link leads to stay. */
    @Test
    fun clearDataTakesOneGamesFilesOnly() {
        ShadowEnvironment.addExternalDir(File(folder.root, "external").path)
        shadowOf(app.packageManager).setPackagesForUid(android.os.Process.myUid(), app.packageName)
        shadowOf(app.getSystemService(AppOpsManager::class.java))
            .setMode("android:manage_external_storage", android.os.Process.myUid(), app.packageName, AppOpsManager.MODE_ALLOWED)
        var links = 0
        forAll(100) { random ->
            val games = listOf("com.game", "com.game.two", "org.x")
            // Some from an earlier build, with their private folder at Android/data.
            for (game in games) {
                if (random.nextBoolean()) {
                    File(GuestStorage.root(), "Android/data/$game/files/save").apply { parentFile!!.mkdirs() }.writeText("x")
                }
            }
            games.forEach(GuestStorage::ensure)
            val outside = folder.newFolder()
            File(outside, "photo.jpg").writeText("mine")
            val kept = HashSet<File>()
            kept += File(outside, "photo.jpg")
            val target = games.random(random)
            for (game in games) {
                repeat(random.nextInt(1, 6)) { number ->
                    val top = when (random.nextInt(4)) {
                        0 -> GuestStorage.obbDir(game)
                        1 -> GuestStorage.externalFilesDir(game)
                        else -> GuestStorage.dataDir(game)
                    }
                    val place = File(top, listOf("files", "files/a/b", "external/files", "cache", "own").random(random)).apply { mkdirs() }
                    val file = File(place, "f$number")
                    if (random.nextInt(3) == 0) {
                        links++
                        val to = listOf(outside, File(outside, "photo.jpg"), File(outside, "missing"), GuestStorage.dataDir("org.x")).random(random)
                        if (!Files.isSymbolicLink(file.toPath()) && !file.exists()) Files.createSymbolicLink(file.toPath(), to.toPath())
                    } else {
                        file.writeText("x")
                        if (game != target || top == GuestStorage.obbDir(game)) kept += file
                    }
                }
            }
            assertTrue(GuestStorage.clear(target))
            assertTrue("$target is gone", !GuestStorage.dataDir(target).exists())
            assertTrue("$target's external files are gone", !GuestStorage.externalFilesDir(target).exists())
            for (file in kept) assertTrue("$file stays when $target is cleared", file.isFile)
            assertTrue("nothing left to clear", !GuestStorage.clear(target))
            assertTrue("no name, no files", !GuestStorage.clear(""))
            games.forEach { assertEquals(it != target, GuestStorage.dataDir(it).exists()) }
            GuestStorage.root().deleteRecursively()
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("links: $links", links > 100)
    }

    /** A film inside the archive plays from a copy with the same bytes, a copy cut short by a kill is made again, and every other address stays. */
    @Test
    fun aFilmOfTheArchivePlaysFromACopy() = forAll(200) { random ->
        val film = random.nextBytes(random.nextInt(1, 200))
        val id = random.nextInt(1, 5)
        val stored = random.nextBoolean()
        val cache = folder.newFolder()
        @Suppress("DEPRECATION")
        val resources = object : Resources(app.assets, app.resources.displayMetrics, app.resources.configuration) {
            override fun getIdentifier(name: String, type: String?, pack: String?) = if (name == "intro" && type == "raw" && pack == GUEST) id else 0
            override fun openRawResource(number: Int): InputStream = if (number == id) ByteArrayInputStream(film) else throw NotFoundException("$number")
            override fun openRawResourceFd(number: Int) = if (number != id || !stored) {
                throw NotFoundException("compressed")
            } else {
                val file = File(cache, "apk").apply { writeBytes(film) }
                android.content.res.AssetFileDescriptor(
                    android.os.ParcelFileDescriptor.open(file, android.os.ParcelFileDescriptor.MODE_READ_ONLY), 0, film.size.toLong(),
                )
            }
        }
        val context = object : ContextWrapper(app) {
            override fun getPackageName() = GUEST
            override fun getResources() = resources
            override fun getCacheDir() = cache
        }
        var shown: Uri? = null
        val view = object : VideoView(app) {
            // Set after the view is built, so its own set-up still reads the application.
            override fun setVideoURI(uri: Uri?, headers: Map<String, String>?) { shown = uri }
            override fun setVideoURI(uri: Uri?) { shown = uri }
        }
        android.view.View::class.java.getDeclaredField("mContext").apply { isAccessible = true }.set(view, context)
        val own = listOf("android.resource://$GUEST/$id", "android.resource://$GUEST/raw/intro").random(random)
        fun play(address: String) = when (random.nextInt(3)) {
            0 -> GuestMedia.setVideoPath(view, address)
            1 -> GuestMedia.setVideoURI(view, Uri.parse(address))
            else -> GuestMedia.setVideoURI(view, Uri.parse(address), mapOf("a" to "b"))
        }
        play(own)
        val copy = File(shown!!.path!!)
        assertEquals("file", shown!!.scheme)
        assertArrayEquals(film, copy.readBytes())
        // Only a stored film tells its length, so only there a short copy shows.
        copy.writeBytes(if (stored) film.copyOf(random.nextInt(film.size)) else ByteArray(0))
        play(own)
        assertArrayEquals("a short copy is made again", film, File(shown!!.path!!).readBytes())
        val other = listOf(
            "android.resource://com.other/raw/intro", "android.resource://$GUEST/raw/none", "android.resource://$GUEST/99",
            "https://a.com/$id", "content://$GUEST/$id", "file:///sdcard/$id.mp4",
        ).random(random)
        play(other)
        assertEquals(Uri.parse(other), shown)
    }

    private fun geocoder(random: Random, field: (Geocoder) -> String?) {
        val name = "com.game${random.nextInt(9)}"
        GuestPendingIntents.host = app
        val geocoder = Geocoder(object : ContextWrapper(app) {
            override fun getPackageName() = name
        })
        assertEquals("made by the archive", name, field(geocoder))
        assertEquals("the location service checks the caller's package against its uid", app.packageName, field(GuestGeocoder.own(geocoder)))
    }

    private fun hidden(owner: Any, name: String): Any? = owner.javaClass.getDeclaredField(name).apply { isAccessible = true }.get(owner)

    @Test
    fun theGeocoderAsksAsTheContainer() = forAll(20) { random -> geocoder(random) { hidden(hidden(it, "mParams")!!, "mPackageName") as String } }

    private companion object {
        const val GUEST = "com.example.game"
    }
}
