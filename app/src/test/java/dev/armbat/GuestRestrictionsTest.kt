// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.os.Bundle
import android.os.UserManager
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * A guest asking for the managed configuration of its own package gets the
 * container's, which is the configuration an administrator gives the process
 * it runs in; the platform would refuse the archive's name (Dropbox's start).
 * Another package's question is the platform's to answer.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestRestrictionsTest {
    private val guest = "com.example.managed"
    private lateinit var users: UserManager

    @Before
    fun setUp() {
        val app = RuntimeEnvironment.getApplication()
        users = app.getSystemService(Context.USER_SERVICE) as UserManager
        GuestProcess.guestPackage = guest
        shadowOf(users).setApplicationRestrictions(
            app.packageName,
            Bundle().apply { putString("server", "https://container.example") },
        )
        shadowOf(users).setApplicationRestrictions(
            "com.example.other",
            Bundle().apply { putString("server", "https://other.example") },
        )
    }

    @After
    fun tearDown() {
        GuestProcess.guestPackage = ""
    }

    @Test
    fun ownPackageGetsTheContainersConfiguration() {
        val answer = GuestRestrictions.getApplicationRestrictions(users, guest)!!
        assertEquals("https://container.example", answer.getString("server"))
    }

    @Test
    fun otherPackagesAreAskedAsNamed() {
        val answer = GuestRestrictions.getApplicationRestrictions(users, "com.example.other")!!
        assertEquals("https://other.example", answer.getString("server"))
    }
}
