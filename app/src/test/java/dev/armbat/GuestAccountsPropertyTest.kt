// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.accounts.Account
import android.accounts.AccountManager
import android.os.Bundle
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import java.io.File
import kotlin.random.Random

/** The archive's own accounts behave as the platform's database does, a process death between any two calls included. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestAccountsPropertyTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val manager = AccountManager.get(RuntimeEnvironment.getApplication())

    @After
    fun reset() = GuestAccounts.use(emptySet(), File(folder.root, "none.json"))

    private class Entry(var password: String?, val data: HashMap<String, String>, val tokens: HashMap<String, String> = HashMap())

    @Test
    fun ownAccountsAreAMapThatOutlivesTheProcess() {
        var games = 0
        forAll(150) { random ->
            val types = setOf("com.game.sync", "com.game.login")
            val file = File(folder.root, "accounts${games++}.json")
            GuestAccounts.use(types, file)
            val model = LinkedHashMap<Account, Entry>()
            val names = List(3) { random.text(12, "\n\"\\\u0000ế") + "n$it" }
            val words = List(4) { random.text(12, "\n\"/ộ") }
            repeat(random.nextInt(1, 25)) {
                val account = Account(names.random(random), types.random(random))
                val key = listOf("k1", "k2", "").random(random)
                val value = words.random(random).takeIf { random.nextInt(4) > 0 }
                val entry = model[account]
                when (random.nextInt(9)) {
                    0, 1, 2 -> {
                        val extras = Bundle().apply {
                            putString("k1", value)
                            putInt("k2", 5) // Not text: the platform reads it back as null.
                        }.takeIf { random.nextBoolean() }
                        assertEquals(entry == null, GuestAccounts.addAccountExplicitly(manager, account, value, extras))
                        if (entry == null) {
                            model[account] = Entry(value, HashMap<String, String>().apply { if (extras != null && value != null) put("k1", value) })
                        }
                    }
                    3 -> assertEquals(model.remove(account) != null, GuestAccounts.removeAccountExplicitly(manager, account))
                    4 -> {
                        GuestAccounts.setUserData(manager, account, key, value)
                        if (value == null) entry?.data?.remove(key) else entry?.data?.put(key, value)
                    }
                    5 -> {
                        // A new password ends the old one's tokens.
                        if (random.nextBoolean()) {
                            GuestAccounts.setPassword(manager, account, value)
                            entry?.password = value
                        } else {
                            GuestAccounts.clearPassword(manager, account)
                            entry?.password = null
                        }
                        entry?.tokens?.clear()
                    }
                    6, 7 -> {
                        GuestAccounts.setAuthToken(manager, account, key, value)
                        if (value == null) entry?.tokens?.remove(key) else entry?.tokens?.put(key, value)
                    }
                    else -> {
                        GuestAccounts.invalidateAuthToken(manager, account.type, value)
                        model.filterKeys { it.type == account.type }.values.forEach { it.tokens.values.removeAll { token -> token == value } }
                    }
                }
                if (random.nextInt(3) == 0) GuestAccounts.use(types, file)
            }
            for (type in types) {
                assertEquals(model.keys.filter { it.type == type }.toSet(), GuestAccounts.getAccountsByType(manager, type).toSet())
            }
            assertEquals(model.keys, GuestAccounts.getAccounts(manager).toSet())
            assertEquals(model.keys, GuestAccounts.getAccountsByType(manager, null).toSet())
            for (name in names) for (type in types) {
                val account = Account(name, type)
                val entry = model[account]
                assertEquals(entry?.password, GuestAccounts.getPassword(manager, account))
                for (key in listOf("k1", "k2", "")) {
                    assertEquals(entry?.data?.get(key), GuestAccounts.getUserData(manager, account, key))
                    assertEquals(entry?.tokens?.get(key), GuestAccounts.peekAuthToken(manager, account, key))
                }
            }
            file.delete()
        }
    }

    /** A type that is not the archive's is the platform's account, and is there with the archive's own in the full list. */
    @Test
    fun otherTypesAreThePlatforms() = forAll(40) { random ->
        GuestAccounts.use(setOf("com.game"), File(folder.root, "own.json").also { it.delete() })
        val other = Account("o${random.nextInt(5)}", "com.other")
        val own = Account("me", "com.game")
        GuestAccounts.addAccountExplicitly(manager, other, "secret", null)
        GuestAccounts.addAccountExplicitly(manager, own, "mine", null)
        assertEquals(listOf(other), manager.getAccountsByType("com.other").toList())
        assertEquals("secret", manager.getPassword(other))
        assertEquals("the platform never hears of the archive's", 0, manager.getAccountsByType("com.game").size)
        assertEquals(setOf(other, own), GuestAccounts.getAccounts(manager).toSet())
        assertEquals(true, GuestAccounts.removeAccountExplicitly(manager, other))
        assertEquals(0, manager.accounts.size)
    }
}
