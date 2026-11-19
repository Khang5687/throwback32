// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Intent
import android.content.IntentFilter
import android.net.Uri
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * An archive's implicit start of its own activity is hosted (Viber starts its
 * splash by action alone and died with ActivityNotFoundException), while a
 * link or a share still goes to the phone's apps.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestImplicitActivityTest {
    private val archive = "com.viber.voip"
    private val container = "dev.armbat.debug"
    private val splash = "com.viber.voip.SplashActivity"
    private val browser = "com.viber.voip.WebActivity"

    private val filters = mapOf(
        splash to listOf(
            IntentFilter("com.viber.voip.action.SPLASH").apply { addCategory(Intent.CATEGORY_DEFAULT) },
        ),
        browser to listOf(
            IntentFilter(Intent.ACTION_VIEW).apply {
                addCategory(Intent.CATEGORY_DEFAULT)
                addCategory(Intent.CATEGORY_BROWSABLE)
                addDataScheme("https")
            },
        ),
        "com.viber.voip.NoDefault" to listOf(IntentFilter("com.viber.voip.action.NO_DEFAULT")),
    )

    private fun resolve(intent: Intent, platformAnswers: Boolean = false) =
        GuestLauncher.implicitArchiveActivity(intent, archive, container, filters) { platformAnswers }

    @Test
    fun ownActionWithNoPackageStartsTheArchivesActivity() {
        assertEquals(splash, resolve(Intent("com.viber.voip.action.SPLASH")))
    }

    @Test
    fun ownActionAnInstalledAppAnswersLeavesTheContainer() {
        assertNull(resolve(Intent("com.viber.voip.action.SPLASH"), platformAnswers = true))
    }

    @Test
    fun filterWithoutDefaultCategoryDoesNotTakeAnActivityStart() {
        assertNull(resolve(Intent("com.viber.voip.action.NO_DEFAULT")))
    }

    @Test
    fun linkWithNoPackageGoesToThePhonesApps() {
        assertNull(resolve(Intent(Intent.ACTION_VIEW, Uri.parse("https://viber.com/"))))
    }

    @Test
    fun linkNamingTheArchiveStaysInIt() {
        val intent = Intent(Intent.ACTION_VIEW, Uri.parse("https://viber.com/")).setPackage(archive)
        assertEquals(browser, resolve(intent, platformAnswers = true))
    }

    @Test
    fun intentForAnotherPackageIsNotTheArchives() {
        assertNull(resolve(Intent("com.viber.voip.action.SPLASH").setPackage("com.example.other")))
    }
}
