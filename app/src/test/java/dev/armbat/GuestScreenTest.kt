// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** The screen a game draws on: its era's size, 1080 with "Sharp picture", as long as the panel in widescreen. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31], qualifiers = "w400dp-h900dp-xhdpi")
class GuestScreenTest {
    private val context = RuntimeEnvironment.getApplication()

    // 800x1800 pixels, 9:20.
    @Before
    fun panel() {
        val panel = context.resources.displayMetrics
        assertEquals(800 to 1800, panel.widthPixels to panel.heightPixels)
    }

    // --- The choice

    @Test
    fun eachGameKeepsItsOwnChoiceAndStartsWithoutIt() {
        assertFalse(GuestScreen.sharp(context, GAME, 1).on)
        GuestScreen.setSharp(context, GAME, true)
        assertTrue(GuestScreen.sharp(context, GAME, 1).on)
        assertFalse(GuestScreen.sharp(context, OTHER, 1).on)
        GuestScreen.setSharp(context, GAME, false)
        assertFalse(GuestScreen.sharp(context, GAME, 1).on)
    }

    @Test
    fun widescreenAndSharpPictureDoNotTouchEachOther() {
        GuestScreen.setSharp(context, GAME, true)
        assertFalse(GuestScreen.widescreen(context))
        GuestScreen.setWidescreen(context, true)
        GuestScreen.setSharp(context, GAME, false)
        assertTrue(GuestScreen.widescreen(context))
    }

    @Test
    fun onlyAGameDrawnBelow1080HasTheChoice() {
        for (targetSdk in listOf(14, 19, 20, 22)) {
            assertTrue("$targetSdk", GuestScreen.canSharpen(targetSdk))
        }
        for (targetSdk in listOf(23, 35)) {
            assertFalse("$targetSdk", GuestScreen.canSharpen(targetSdk))
        }
    }

    // --- The size

    @Test
    fun offIsTheScreenTheGameWasMadeFor() = sizes(
        sharp = false,
        wide = false,
        14 to (480 to 800), 19 to (480 to 800),
        20 to (720 to 1280), 22 to (720 to 1280),
        23 to (1080 to 1920),
    )

    @Test
    fun onIs1080ForEveryGame() = sizes(
        sharp = true,
        wide = false,
        14 to (1080 to 1920), 19 to (1080 to 1920),
        20 to (1080 to 1920), 22 to (1080 to 1920),
        23 to (1080 to 1920),
    )

    @Test
    fun widescreenGivesTheEraItsLongSideFromThePanel() = sizes(
        sharp = false,
        wide = true,
        14 to (480 to 1080), 19 to (480 to 1080),
        20 to (720 to 1620), 22 to (720 to 1620),
        23 to (1080 to 2430),
    )

    @Test
    fun widescreenAndSharpPictureGoTogether() = sizes(
        sharp = true,
        wide = true,
        14 to (1080 to 2430), 19 to (1080 to 2430),
        20 to (1080 to 2430), 22 to (1080 to 2430),
        23 to (1080 to 2430),
    )

    /** Up to Android 14 displayMetrics is the window without its cutout and navigation bar; the picture covers those too. */
    @Test
    fun widescreenCountsTheCutoutAndTheNavigationBar() {
        val panel = context.resources.displayMetrics
        for ((width, height) in listOf(800 to 1650, 1700 to 750)) {
            panel.widthPixels = width
            panel.heightPixels = height
            sizes(sharp = false, wide = true, 19 to (480 to 1080), 23 to (1080 to 2430))
        }
    }

    /** Checks each targetSdk's short and long side, upright and lying. */
    private fun sizes(sharp: Boolean, wide: Boolean, vararg expected: Pair<Int, Pair<Int, Int>>) {
        GuestScreen.setWidescreen(context, wide)
        for ((targetSdk, sides) in expected) {
            val (short, long) = sides
            assertEquals("$targetSdk upright", short to long, GuestScreen.size(context, targetSdk, sharp, landscape = false))
            assertEquals("$targetSdk lying", long to short, GuestScreen.size(context, targetSdk, sharp, landscape = true))
        }
    }

    private companion object {
        const val GAME = "com.glu.dragons"
        const val OTHER = "com.example.other"
    }
}
