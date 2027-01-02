// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** A permission box closed with Back comes twice, not at every start. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [33])
class PermissionBoxesTest {
    private val context = RuntimeEnvironment.getApplication()

    /** One start of [game], as MainActivity.run does it; what the player was asked for. */
    private fun start(game: String, vararg missing: String): List<String> =
        PermissionBoxes.left(context, game, missing.toList()).also {
            if (it.isNotEmpty()) PermissionBoxes.opened(context, game, it)
        }

    @Test
    fun eachPermissionOfAGameIsAskedForTwice() {
        assertEquals(listOf("notes"), start("com.game", "notes"))
        // An update wants one more: that one still has both its turns.
        assertEquals(listOf("notes", "camera"), start("com.game", "notes", "camera"))
        assertEquals(listOf("camera"), start("com.game", "notes", "camera"))
        assertEquals(emptyList<String>(), start("com.game", "notes", "camera"))
        assertEquals("another game", listOf("notes"), start("com.game.two", "notes"))
    }

    @Test
    fun aGameThatIsAddedAgainStartsAfresh() {
        repeat(2) {
            start("com.game", "notes")
            start("com.game.two", "notes")
        }
        PermissionBoxes.forget(context, "com.game")
        assertEquals(listOf("notes"), start("com.game", "notes"))
        assertEquals(emptyList<String>(), start("com.game.two", "notes"))
    }
}
