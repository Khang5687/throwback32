// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.Environment
import android.os.Looper
import android.provider.Settings
import androidx.lifecycle.ViewModelProvider
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.android.controller.ActivityController
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment
import java.io.File
import java.util.concurrent.TimeUnit

/** A game is added before "All files access" is on: the app asks for it, and goes on with the same files. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class WaitingPickTest {
    private val app = RuntimeEnvironment.getApplication()
    private val file = Uri.parse("content://files/game.apk")

    @Before
    fun setUp() {
        ShadowEnvironment.addExternalDir(File(app.cacheDir, "external").path)
        shadowOf(app.packageManager).setPackagesForUid(android.os.Process.myUid(), app.packageName)
        access(false)
        // A debug build has a folder of its own to fall back on; the released app has not.
        GuestStorage::class.java.getDeclaredField("privateTree").apply { isAccessible = true }.set(GuestStorage, null)
    }

    private fun access(on: Boolean) {
        shadowOf(app.getSystemService(AppOpsManager::class.java)).setMode(
            "android:manage_external_storage", // AppOpsManager.OPSTR_MANAGE_EXTERNAL_STORAGE, hidden
            android.os.Process.myUid(),
            app.packageName,
            if (on) AppOpsManager.MODE_ALLOWED else AppOpsManager.MODE_ERRORED,
        )
        assertEquals(on, Environment.isExternalStorageManager())
    }

    /** Lets the shell draw and work until [done]; false when that does not come. */
    private fun until(patience: Long = 20_000, done: () -> Boolean): Boolean {
        val end = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(patience)
        while (!done()) {
            if (System.nanoTime() > end) {
                return false
            }
            shadowOf(Looper.getMainLooper()).idleFor(20, TimeUnit.MILLISECONDS)
            Thread.sleep(5)
        }
        return true
    }

    private fun openedFile(): ActivityController<MainActivity> =
        Robolectric.buildActivity(MainActivity::class.java, Intent(Intent.ACTION_VIEW, file))

    /** When the last import began, or 0: the file itself can not be read here. */
    private val ActivityController<MainActivity>.importedAt: Long
        get() = ViewModelProvider(get())[ImportModel::class.java].pickedAt

    private var screens = 0

    /** How often the app opened the access screen so far. */
    private fun asked(): Int {
        screens += generateSequence { shadowOf(app).nextStartedActivity }
            .count { it.action == Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION }
        return screens
    }

    @Test
    fun theFileIsImportedOnceTheAccessIsThere() {
        val activity = openedFile().setup()
        assertTrue(until { asked() > 0 })
        activity.pause().stop()
        assertEquals("one screen", 1, asked())
        assertEquals(0, activity.importedAt)
        access(true)
        activity.start().resume()
        assertTrue(until { activity.importedAt > 0 })
    }

    @Test
    fun aNoForgetsTheFile() {
        val activity = openedFile().setup()
        assertTrue(until { asked() > 0 })
        activity.pause().stop()
        activity.start().resume()
        activity.pause().stop()
        access(true)
        activity.start().resume()
        assertFalse(until(1_000) { activity.importedAt > 0 })
        assertEquals("not asked again", 1, asked())
    }

    @Test
    fun theFileOutlivesTheActivity() {
        val saved = Bundle()
        val first = openedFile().setup()
        assertTrue(until { asked() > 0 })
        first.pause().stop().saveInstanceState(saved).destroy()
        access(true)
        val next = openedFile().create(saved).start().restoreInstanceState(saved).resume().visible()
        assertTrue(until { next.importedAt > 0 })

        // Imported, it is not in the next saved state.
        val after = Bundle()
        next.pause().stop().saveInstanceState(after).destroy()
        val last = openedFile().create(after).start().restoreInstanceState(after).resume().visible()
        assertFalse(until(1_000) { last.importedAt > 0 })
    }

    @Test
    fun theWayFromThePickerToTheAccessScreenIsNoAnswer() {
        val pick = WaitingPick()
        pick.left()
        pick.keep(listOf(file))
        assertEquals(emptyList<Uri>(), pick.back(access = false))
        assertEquals(listOf(file), pick.files)
        pick.left()
        assertEquals(listOf(file), pick.back(access = true))
        assertEquals(emptyList<Uri>(), pick.back(access = true))
    }
}
