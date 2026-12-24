// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.Application
import android.content.Context
import android.content.pm.ActivityInfo
import android.content.pm.ApplicationInfo
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * A phone gives every activity a title before its onCreate: attach() is handed
 * the activity's label. The launcher makes a guest activity without attach().
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestActivityTitleTest {
    class Game : Activity() {
        var titleChanges = 0

        override fun onTitleChanged(title: CharSequence?, color: Int) {
            titleChanges++
            super.onTitleChanged(title, color)
        }
    }

    /** What the constructor of Apportable's com.apportable.ui.Window does with its context. */
    class GameWindow(context: Context) {
        val name: String = (context as Activity).title!!.toString() + "(UIKit)"
    }

    private val app: Application = RuntimeEnvironment.getApplication()

    private fun declared(
        own: String? = null,
        ownId: Int = 0,
        shared: String? = null,
        sharedId: Int = 0,
    ) = ActivityInfo().apply {
        packageName = app.packageName
        name = "com.example.game.Start"
        nonLocalizedLabel = own
        labelRes = ownId
        applicationInfo = ApplicationInfo(app.applicationInfo).apply {
            nonLocalizedLabel = shared
            labelRes = sharedId
        }
    }

    @Test
    fun aGameWindowReadsTheTitleOfTheActivityTheLauncherMade() {
        val game = Game()
        GuestLauncher.attachBaseContext(game, app)
        assertNull("the case is not the launcher's: a title is there already", game.title)

        GuestLauncher.giveTitle(game, declared(shared = "Blocks"), app.resources)

        assertEquals("Blocks(UIKit)", GameWindow(game).name)
        assertEquals("the game's own onTitleChanged ran before onCreate", 0, game.titleChanges)
    }

    // The platform's own ActivityInfo.loadLabel is the reference, over every
    // mix of a label that is absent, plain text, a string, or a bad id.
    @Test
    fun theTitleIsTheOneThePlatformLoads() {
        val ids = listOf(0, R.string.app_name, R.string.error_no_activity, 0x7f7f7f7f)
        val texts = listOf(null, "Plain")
        for (own in texts) for (ownId in ids) for (shared in texts) for (sharedId in ids) {
            val info = declared(own, ownId, shared, sharedId)
            assertEquals(
                "own=$own/$ownId shared=$shared/$sharedId",
                info.loadLabel(app.packageManager).toString(),
                GuestLauncher.activityLabel(info, app.resources).toString(),
            )
        }
    }
}
