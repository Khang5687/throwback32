// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.net.Uri
import android.os.Looper
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/** What the shell hears of an import that was cancelled. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ImportModelTest {
    @Test
    fun aCancelStillReportsBack() {
        val model = ImportModel(RuntimeEnvironment.getApplication())
        model.start(listOf(Uri.parse("content://dev.armbat.none/game.apk")))
        assertTrue(model.running)
        model.cancel()
        for (attempt in 1..500) {
            shadowOf(Looper.getMainLooper()).idle()
            if (!model.running) {
                break
            }
            Thread.sleep(10)
        }

        assertFalse(model.running)
        // Not null: the library list reloads on it, as a first game may be in.
        assertEquals(emptyList<ImportResult>(), model.results)
    }
}
