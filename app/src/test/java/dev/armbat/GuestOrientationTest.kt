// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.pm.ActivityInfo.SCREEN_ORIENTATION_BEHIND
import android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
import android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
import android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR
import android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
import android.content.pm.ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The window follows the archive's front activity, as on a phone held upright. */
class GuestOrientationTest {
    private var asked = SCREEN_ORIENTATION_UNSPECIFIED
    private var windowSideways = false
    private var canvasSideways = false
    private val orientation = GuestOrientation({ asked }, { asked = it }, { windowSideways }, { canvasSideways = it })

    /** The phone gets round to turning the window, and the canvas follows (GuestLauncher.onConfigurationChanged). */
    private fun phoneTurns() {
        windowSideways = GuestOrientation.landscape(asked) ?: false
        canvasSideways = windowSideways
    }

    /** Zombies Ate My Friends: the game never started on the upright surface its download screen left. */
    @Test
    fun aGameThatDeclaresLandscapeHasItBeforeItsOnCreate() {
        for (declared in listOf(SCREEN_ORIENTATION_LANDSCAPE, SCREEN_ORIENTATION_SENSOR_LANDSCAPE)) {
            asked = SCREEN_ORIENTATION_UNSPECIFIED
            canvasSideways = false

            orientation.open(declared)

            assertEquals(declared, asked)
            assertTrue(canvasSideways)
        }
    }

    @Test
    fun anActivityThatDeclaresNoneKeepsTheOneBeforeIt() {
        orientation.open(SCREEN_ORIENTATION_LANDSCAPE)
        for (declared in listOf(SCREEN_ORIENTATION_UNSPECIFIED, SCREEN_ORIENTATION_BEHIND)) {
            orientation.open(declared)

            assertEquals(SCREEN_ORIENTATION_LANDSCAPE, asked)
            assertTrue(canvasSideways)
        }
    }

    @Test
    fun theActivityBelowGetsItsOwnBack() {
        orientation.open(SCREEN_ORIENTATION_LANDSCAPE)
        phoneTurns()
        val left = orientation.leave()
        orientation.open(SCREEN_ORIENTATION_PORTRAIT)
        assertFalse(canvasSideways)
        phoneTurns()

        orientation.follow(left)

        assertEquals(SCREEN_ORIENTATION_LANDSCAPE, asked)
        assertTrue(canvasSideways)
    }

    /** One that follows the phone takes the window's shape now, and the phone's own turn after it. */
    @Test
    fun anActivityThatFollowsThePhoneEndsInThePhonesShape() {
        for (own in listOf(SCREEN_ORIENTATION_UNSPECIFIED, SCREEN_ORIENTATION_SENSOR)) {
            for (turnedMeanwhile in listOf(false, true)) {
                asked = own
                phoneTurns()
                val left = orientation.leave()
                orientation.open(SCREEN_ORIENTATION_LANDSCAPE)
                if (turnedMeanwhile) {
                    phoneTurns()
                }

                orientation.follow(left)

                assertEquals(own, asked)
                assertEquals("the canvas is not the window's", windowSideways, canvasSideways)
                phoneTurns()
                assertFalse(canvasSideways)
            }
        }
    }
}
