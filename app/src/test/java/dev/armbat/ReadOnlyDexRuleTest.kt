// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * Which archives may load a writable dex file. A device refuses one only to
 * an application that targets API 34 or later; Facebook (target 29) merges the
 * writable zips it unpacks, and with the container's own rule it died at
 * start with FBDex101. An archive that targets 34 must keep the rule.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ReadOnlyDexRuleTest {
    @Test
    fun olderTargetsMayLoadWritableDex() {
        assertFalse(GuestLauncher.enforcesReadOnlyDex(29))
        assertFalse(GuestLauncher.enforcesReadOnlyDex(33))
    }

    @Test
    fun currentOrUnknownTargetsKeepTheRule() {
        assertTrue(GuestLauncher.enforcesReadOnlyDex(34))
        assertTrue(GuestLauncher.enforcesReadOnlyDex(36))
        assertTrue(GuestLauncher.enforcesReadOnlyDex(0))
    }
}
