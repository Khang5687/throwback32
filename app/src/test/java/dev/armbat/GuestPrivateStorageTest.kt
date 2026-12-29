// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import android.app.Application
import android.content.Context
import android.hardware.display.DisplayManager
import android.view.Display
import android.view.WindowManager
import java.io.File
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment
import org.robolectric.shadows.ShadowDisplayManager

/**
 * Each guest keeps its private storage in its own tree, the folder native code
 * reaches through /data/data/<package>: two guests never share a preferences
 * file, a database or a file opened by name, and old files the container's
 * folder still holds go to the first guest that asks for them by name.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestPrivateStorageTest {
    private lateinit var app: Application

    // The platform caches preferences per file for the whole process, so each
    // test uses packages of its own instead of reusing a cleaned folder.
    private val first = "com.example.first.${System.nanoTime()}"
    private val second = "com.example.second.${System.nanoTime()}"

    @Before
    fun setUp() {
        app = RuntimeEnvironment.getApplication()
        // GuestStorage keeps every guest tree under shared storage; here that
        // is a folder of the test's own.
        val external = File(app.cacheDir, "external").apply { mkdirs() }
        ShadowEnvironment.setExternalStorageDirectory(external.toPath())
    }

    @Test
    fun twoGuestsDoNotSharePreferences() {
        val a = guest(first)
        val b = guest(second)
        assertTrue(a.getSharedPreferences(COCOS, Context.MODE_PRIVATE).edit().putInt("level", 7).commit())

        assertFalse(b.getSharedPreferences(COCOS, Context.MODE_PRIVATE).contains("level"))
        assertEquals(7, a.getSharedPreferences(COCOS, Context.MODE_PRIVATE).getInt("level", 0))
        assertTrue(File(GuestStorage.dataDir(first), "shared_prefs/$COCOS.xml").isFile)
        assertFalse(File(GuestStorage.dataDir(second), "shared_prefs/$COCOS.xml").exists())
        assertFalse(File(app.dataDir, "shared_prefs/$COCOS.xml").exists())
    }

    @Test
    fun filesOpenedByNameAreTheGuestsFilesDir() {
        val a = guest(first)
        val b = guest(second)
        a.openFileOutput("save.dat", Context.MODE_PRIVATE).use { it.write(byteArrayOf(1, 2)) }
        a.openFileOutput("save.dat", Context.MODE_APPEND).use { it.write(byteArrayOf(3)) }

        assertArrayEquals(byteArrayOf(1, 2, 3), File(a.filesDir, "save.dat").readBytes())
        assertArrayEquals(byteArrayOf(1, 2, 3), a.openFileInput("save.dat").use { it.readBytes() })
        assertTrue("save.dat" in a.fileList())
        assertFalse("save.dat" in b.fileList())
        assertEquals(File(a.filesDir, "save.dat"), a.getFileStreamPath("save.dat"))
    }

    @Test
    fun databasesAndDirsLiveInTheGuestTree() {
        val a = guest(first)
        val root = GuestStorage.dataDir(first)
        a.openOrCreateDatabase("scores.db", Context.MODE_PRIVATE, null).use {
            it.execSQL("CREATE TABLE t (x INTEGER)")
        }

        assertEquals(File(root, "databases/scores.db"), a.getDatabasePath("scores.db"))
        assertTrue(File(root, "databases/scores.db").isFile)
        assertTrue("scores.db" in a.databaseList())
        assertFalse("scores.db" in guest(second).databaseList())
        assertEquals(File(root, "app_textures"), a.getDir("textures", Context.MODE_PRIVATE))
        assertEquals(root, a.dataDir)
        assertEquals(root.absolutePath, a.applicationInfo.dataDir)
        assertTrue(a.deleteDatabase("scores.db"))
        assertFalse(File(root, "databases/scores.db").exists())
    }

    /** A game added new: its Java half's two folders are apart, and the external one is where a path built by hand leads. */
    @Test
    fun aNewGuestMayDeleteItsExternalFolder() {
        val uid = android.os.Process.myUid()
        ShadowEnvironment.addExternalDir(File(app.cacheDir, "external").path)
        shadowOf(app.packageManager).setPackagesForUid(uid, app.packageName)
        shadowOf(app.getSystemService(AppOpsManager::class.java))
            .setMode("android:manage_external_storage", uid, app.packageName, AppOpsManager.MODE_ALLOWED)
        val a = guest(first)
        a.openFileOutput("save.dat", Context.MODE_PRIVATE).use { it.write(1) }
        val built = File(GuestEnvironment.getExternalStorageDirectory(), "Android/data/$first")
        assertEquals(File(built, "files"), a.getExternalFilesDir(null))
        assertEquals(File(built, "cache"), a.externalCacheDir)
        assertEquals(a.dataDir.absolutePath, a.applicationInfo.dataDir)

        assertTrue(built.deleteRecursively())
        assertEquals(listOf("save.dat"), a.filesDir.list()!!.toList())
        assertTrue(a.getExternalFilesDir(null)!!.isDirectory)
        assertEquals(File(GuestStorage.root(), "Android/private/$first"), a.dataDir)
    }

    @Test
    fun oldContainerPreferencesMoveToTheFirstGuestOnly() {
        val old = File(app.dataDir, "shared_prefs/Saves$first.xml")
        old.parentFile!!.mkdirs()
        old.writeText(
            "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n" +
                "<map>\n    <int name=\"coins\" value=\"42\" />\n</map>\n",
        )
        val own = File(app.dataDir, "shared_prefs/armbat.screen.xml")
        own.writeText("<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<map />\n")

        val a = guest(first)
        val b = guest(second)
        assertEquals(42, a.getSharedPreferences("Saves$first", Context.MODE_PRIVATE).getInt("coins", 0))
        assertEquals(0, b.getSharedPreferences("Saves$first", Context.MODE_PRIVATE).getInt("coins", 0))
        assertFalse(old.exists())
        assertTrue(File(GuestStorage.dataDir(first), "shared_prefs/Saves$first.xml").isFile)

        // The container's own settings stay where the container reads them.
        a.getSharedPreferences("armbat.screen", Context.MODE_PRIVATE)
        assertTrue(own.isFile)
    }

    @Test
    fun windowManagerAnswersTheGuestScreen() {
        val id = ShadowDisplayManager.addDisplay("w1280dp-h720dp")
        val screen = app.getSystemService(DisplayManager::class.java).getDisplay(id)
        val a = guest(first, screen)

        @Suppress("DEPRECATION")
        val display = a.getSystemService(WindowManager::class.java).defaultDisplay
        assertEquals(id, display.displayId)
    }

    private fun guest(
        pkg: String,
        display: Display = app.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY),
    ): GuestLauncher.GuestContext =
        GuestLauncher.GuestContext(
            app,
            app.resources,
            javaClass.classLoader!!,
            "/nonexistent.apk",
            null,
            null,
            display,
            pkg,
            startGuest = { false },
            services = GuestServices({ null }, { _, _, _ -> error("no services") }),
            slots = GuestSlots(app, "/nonexistent.apk", pkg, GuestServiceProcesses.read(app, "/nonexistent.apk"), ownProcess = null),
            guestResourcesFor = { null },
        )

    private companion object {
        const val COCOS = "Cocos2dxPrefsFile"
    }
}
