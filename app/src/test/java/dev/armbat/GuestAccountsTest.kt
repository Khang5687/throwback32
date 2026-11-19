// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.accounts.Account
import android.accounts.AccountManager
import android.os.Bundle
import android.util.Xml
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.xmlpull.v1.XmlPullParser
import java.io.File
import java.io.StringReader

/**
 * Shazam 4.3 adds an account of its own type in MainActivity.onCreate. On a
 * phone it owns the type through its authenticator; for the container's uid
 * the platform throws. The guest's own types live in its own store, kept
 * across launches; every other type stays the platform's.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestAccountsTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val manager = AccountManager.get(RuntimeEnvironment.getApplication())
    private val own = "com.shazam.android"

    @After
    fun tearDown() {
        GuestAccounts.use(emptySet(), File(folder.root, "none.json"))
    }

    @Test
    fun ownTypeAccountIsTheGuestsAcrossLaunches() {
        val file = File(folder.root, "com.shazam.android.json")
        GuestAccounts.use(setOf(own), file)
        val sync = Account("Sync", own)
        val extras = Bundle().apply {
            putString("user", "u1")
            putInt("count", 3)
        }

        assertTrue(GuestAccounts.addAccountExplicitly(manager, sync, null, extras))
        assertFalse(GuestAccounts.addAccountExplicitly(manager, sync, null, null))
        GuestAccounts.setAuthToken(manager, sync, "session", "t1")
        assertEquals(0, manager.getAccountsByType(own).size)

        // The next launch reads what this one kept.
        GuestAccounts.use(setOf(own), file)
        assertArrayEquals(arrayOf(sync), GuestAccounts.getAccountsByType(manager, own))
        assertTrue(sync in GuestAccounts.getAccounts(manager))
        assertEquals("u1", GuestAccounts.getUserData(manager, sync, "user"))
        assertNull(GuestAccounts.getUserData(manager, sync, "count"))
        assertEquals("t1", GuestAccounts.peekAuthToken(manager, sync, "session"))

        GuestAccounts.setPassword(manager, sync, "p")
        assertEquals("p", GuestAccounts.getPassword(manager, sync))
        assertNull(GuestAccounts.peekAuthToken(manager, sync, "session"))

        assertTrue(GuestAccounts.removeAccountExplicitly(manager, sync))
        assertEquals(0, GuestAccounts.getAccountsByType(manager, own).size)
    }

    @Test
    fun otherTypesStayWithThePlatform() {
        GuestAccounts.use(setOf(own), File(folder.root, "com.shazam.android.json"))
        val google = Account("someone@example.com", "com.google")

        GuestAccounts.addAccountExplicitly(manager, google, null, null)

        assertArrayEquals(arrayOf(google), manager.getAccountsByType("com.google"))
        assertArrayEquals(arrayOf(google), GuestAccounts.getAccountsByType(manager, "com.google"))
    }

    @Test
    fun authenticatorFileNamesTheOwnType() {
        val parser = Xml.newPullParser().apply {
            setFeature(XmlPullParser.FEATURE_PROCESS_NAMESPACES, true)
            setInput(
                StringReader(
                    """<?xml version="1.0" encoding="utf-8"?>
                    <account-authenticator xmlns:android="http://schemas.android.com/apk/res/android"
                        android:accountType="com.shazam.android" android:label="Shazam" />""",
                ),
            )
        }

        assertEquals("com.shazam.android", GuestAccounts.authenticatorType(parser, null))
    }
}
