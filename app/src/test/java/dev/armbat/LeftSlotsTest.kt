// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.app.Application
import android.os.Process
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowProcess

/**
 * A game's service in a slot process can outlive the game. The next game's
 * start ends it: both would use one library folder. This process and the crash
 * watcher's live on.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class LeftSlotsTest {
    private val app: Application = RuntimeEnvironment.getApplication()

    private fun process(name: String, id: Int) =
        ActivityManager.RunningAppProcessInfo(app.packageName + name, id, arrayOf(app.packageName))

    @Test
    fun everySlotIsStoppedAndKilled() {
        val own = Process.myPid()
        shadowOf(app.getSystemService(ActivityManager::class.java)).setProcesses(
            listOf(process("", own), process(":report", own + 1), process(":slot0", own + 2), process(":slot7", own + 3)),
        )
        SavedTranslations.stopGameProcesses(app)
        val stopped = generateSequence { shadowOf(app).nextStoppedService }.map { it.component!!.className }.toList()
        assertEquals((0 until GuestSlotService.SLOTS).map(GuestSlotService::className), stopped)
        assertTrue(ShadowProcess.wasKilled(own + 2))
        assertTrue(ShadowProcess.wasKilled(own + 3))
        assertFalse(ShadowProcess.wasKilled(own))
        assertFalse(ShadowProcess.wasKilled(own + 1))
    }
}
