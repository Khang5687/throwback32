// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.accounts.Account
import android.accounts.AccountManager
import android.content.Context
import android.content.pm.PackageManager
import android.content.res.Resources
import android.content.res.XmlResourceParser
import android.os.Bundle
import org.json.JSONArray
import org.json.JSONObject
import org.xmlpull.v1.XmlPullParser
import java.io.File

/**
 * Where a guest's AccountManager calls for its own account types land.
 *
 * An application that declares an account authenticator (a service with
 * `android.accounts.AccountAuthenticator` meta-data naming an
 * `<account-authenticator android:accountType=...>` file) owns that type on a
 * phone: it may add, remove and read accounts of it without asking anyone.
 * The platform knows a type's owner from the installed packages, and the
 * archive is not installed, so for the container's uid the guest's own type
 * belongs to nobody and AccountManagerService throws "cannot explicitly add
 * accounts of type". Shazam 4.3 (top 50) adds a "Sync" account of its own type
 * in MainActivity.onCreate, with no catch, to request a sync of its tags; 11
 * more top-50 archives that declare an authenticator call addAccountExplicitly
 * too (Telegram, WhatsApp, Viber, Skype, Dropbox, ...).
 *
 * Accounts of the archive's own types are kept here instead, one file per
 * guest in the container's private storage (account passwords and tokens stay
 * out of the shared tree the guest's files live in). Every other type goes to
 * the platform, which answers the container's uid the way it answers any app
 * that does not own the type, the same answer the archive gets on a phone.
 *
 * Not covered: the platform's sync engine never runs the guest's sync adapter
 * (its service is not registered), and calls that go through the
 * authenticator (getAuthToken, addAccount, removeAccount, confirmCredentials)
 * still reach the platform, which has no authenticator for the type.
 *
 * [GuestDex] redirects the archive's call sites here, the receiver first.
 */
object GuestAccounts {

    private const val TAG = "Armbat"
    private const val AUTHENTICATOR_META = "android.accounts.AccountAuthenticator"
    private const val AUTHENTICATOR_TAG = "account-authenticator"
    private const val ANDROID_NS = "http://schemas.android.com/apk/res/android"
    private const val FOLDER = "guest-accounts"

    private class Archive(val context: Context, val apkPath: String, val packageName: String)

    @Volatile
    private var archive: Archive? = null

    @Volatile
    private var store: Store? = null

    /** The guest this process runs; its types are read on first use. */
    fun start(context: Context, apkPath: String, packageName: String) {
        archive = Archive(context.applicationContext ?: context, apkPath, packageName)
        store = null
    }

    /** Tests: a store over the given types and file, without an archive. */
    internal fun use(types: Set<String>, file: File) {
        archive = null
        store = Store(types, file)
    }

    private fun store(): Store? {
        store?.let { return it }
        val guest = archive ?: return null
        synchronized(this) {
            store?.let { return it }
            val types = runCatching { ownTypes(guest.context, guest.apkPath) }
                .onFailure { ArmbatLog.w(TAG, "accounts: cannot read the archive's authenticators: $it") }
                .getOrDefault(emptySet())
            if (types.isNotEmpty()) {
                ArmbatLog.i(TAG, "accounts: own types ${types.joinToString()}")
            }
            val file = File(File(guest.context.filesDir, FOLDER), "${guest.packageName}.json")
            return Store(types, file).also { store = it }
        }
    }

    /** The store when the type is the archive's own, else null (the platform's). */
    private fun own(type: String?): Store? = store()?.takeIf { type != null && type in it.types }

    /**
     * The account types of the archive's authenticators, read the way the
     * platform's RegisteredServicesCache reads them: the service's meta-data
     * names an XML file whose root carries android:accountType.
     */
    private fun ownTypes(context: Context, apkPath: String): Set<String> {
        val pm = context.packageManager
        @Suppress("DEPRECATION")
        val info = pm.getPackageArchiveInfo(apkPath, PackageManager.GET_SERVICES or PackageManager.GET_META_DATA)
            ?: return emptySet()
        val ids = info.services.orEmpty().mapNotNull { service ->
            service.metaData?.getInt(AUTHENTICATOR_META, 0)?.takeIf { it != 0 }
        }
        if (ids.isEmpty()) return emptySet()
        val app = info.applicationInfo ?: return emptySet()
        app.sourceDir = apkPath
        app.publicSourceDir = apkPath
        val resources = pm.getResourcesForApplication(app)
        return ids.mapNotNull { id ->
            runCatching { resources.getXml(id).use { authenticatorType(it, resources) } }.getOrNull()
        }.toSet()
    }

    /** android:accountType of an `<account-authenticator>` file; a string reference is resolved. */
    internal fun authenticatorType(parser: XmlPullParser, resources: Resources?): String? {
        while (true) {
            when (parser.next()) {
                XmlPullParser.END_DOCUMENT -> return null
                XmlPullParser.START_TAG -> if (parser.name == AUTHENTICATOR_TAG) {
                    val reference = (parser as? XmlResourceParser)?.getAttributeResourceValue(ANDROID_NS, "accountType", 0) ?: 0
                    val type = if (reference != 0 && resources != null) {
                        resources.getString(reference)
                    } else {
                        parser.getAttributeValue(ANDROID_NS, "accountType")
                    }
                    return type?.takeIf { it.isNotEmpty() }
                }
            }
        }
    }

    @JvmStatic
    fun addAccountExplicitly(manager: AccountManager, account: Account, password: String?, extras: Bundle?): Boolean =
        own(account.type)?.add(account, password, extras) ?: manager.addAccountExplicitly(account, password, extras)

    @JvmStatic
    fun addAccountExplicitly(
        manager: AccountManager,
        account: Account,
        password: String?,
        extras: Bundle?,
        visibility: Map<String, Int>?,
    ): Boolean = own(account.type)?.add(account, password, extras)
        ?: manager.addAccountExplicitly(account, password, extras, visibility)

    @JvmStatic
    fun removeAccountExplicitly(manager: AccountManager, account: Account): Boolean =
        own(account.type)?.remove(account) ?: manager.removeAccountExplicitly(account)

    @JvmStatic
    fun getAccountsByType(manager: AccountManager, type: String?): Array<Account> {
        own(type)?.let { return it.accounts(type) }
        val platform = manager.getAccountsByType(type)
        // A null type asks for every account the caller may see, its own included.
        return if (type == null) platform + store()?.accounts(null).orEmpty() else platform
    }

    @JvmStatic
    fun getAccounts(manager: AccountManager): Array<Account> =
        manager.accounts + store()?.accounts(null).orEmpty()

    @JvmStatic
    fun getUserData(manager: AccountManager, account: Account, key: String): String? {
        val store = own(account.type) ?: return manager.getUserData(account, key)
        return store.read(account) { it.userData[key] }
    }

    @JvmStatic
    fun setUserData(manager: AccountManager, account: Account, key: String, value: String?) {
        val store = own(account.type) ?: return manager.setUserData(account, key, value)
        store.write(account) { if (value == null) it.userData.remove(key) else it.userData[key] = value }
    }

    @JvmStatic
    fun getPassword(manager: AccountManager, account: Account): String? {
        val store = own(account.type) ?: return manager.getPassword(account)
        return store.read(account) { it.password }
    }

    @JvmStatic
    fun setPassword(manager: AccountManager, account: Account, password: String?) {
        val store = own(account.type) ?: return manager.setPassword(account, password)
        // The platform drops the account's tokens with its old password.
        store.write(account) {
            it.password = password
            it.tokens.clear()
        }
    }

    @JvmStatic
    fun clearPassword(manager: AccountManager, account: Account) {
        if (own(account.type) == null) return manager.clearPassword(account)
        setPassword(manager, account, null)
    }

    @JvmStatic
    fun peekAuthToken(manager: AccountManager, account: Account, authTokenType: String): String? {
        val store = own(account.type) ?: return manager.peekAuthToken(account, authTokenType)
        return store.read(account) { it.tokens[authTokenType] }
    }

    @JvmStatic
    fun setAuthToken(manager: AccountManager, account: Account, authTokenType: String, authToken: String?) {
        val store = own(account.type) ?: return manager.setAuthToken(account, authTokenType, authToken)
        store.write(account) {
            if (authToken == null) it.tokens.remove(authTokenType) else it.tokens[authTokenType] = authToken
        }
    }

    @JvmStatic
    fun invalidateAuthToken(manager: AccountManager, accountType: String, authToken: String?) {
        val store = own(accountType) ?: return manager.invalidateAuthToken(accountType, authToken)
        if (authToken != null) store.invalidate(accountType, authToken)
    }

    /** The archive's own accounts, saved after every change, as the platform's database is. */
    internal class Store(val types: Set<String>, private val file: File) {

        class Entry(var password: String?, val userData: MutableMap<String, String>, val tokens: MutableMap<String, String>)

        private val entries = LinkedHashMap<Account, Entry>()

        init {
            load()
        }

        @Synchronized
        fun add(account: Account, password: String?, extras: Bundle?): Boolean {
            if (account in entries) return false
            // The platform keeps the String extras as user data; any other value reads back as null.
            val userData = HashMap<String, String>()
            extras?.keySet()?.forEach { key ->
                extras.getString(key)?.let { userData[key] = it }
            }
            entries[account] = Entry(password, userData, HashMap())
            save()
            return true
        }

        @Synchronized
        fun remove(account: Account): Boolean = (entries.remove(account) != null).also { if (it) save() }

        @Synchronized
        fun accounts(type: String?): Array<Account> =
            entries.keys.filter { type == null || it.type == type }.toTypedArray()

        @Synchronized
        fun <T> read(account: Account, get: (Entry) -> T?): T? = entries[account]?.let(get)

        /** A change to an account that does not exist is ignored, as the platform does. */
        @Synchronized
        fun write(account: Account, change: (Entry) -> Unit) {
            val entry = entries[account] ?: return
            change(entry)
            save()
        }

        @Synchronized
        fun invalidate(type: String, token: String) {
            var changed = false
            for ((account, entry) in entries) {
                if (account.type == type) changed = entry.tokens.values.removeAll { it == token } || changed
            }
            if (changed) save()
        }

        private fun load() {
            if (!file.isFile) return
            try {
                val list = JSONArray(file.readText())
                for (i in 0 until list.length()) {
                    val item = list.getJSONObject(i)
                    val account = Account(item.getString("name"), item.getString("type"))
                    entries[account] = Entry(
                        if (item.isNull("password")) null else item.getString("password"),
                        map(item.optJSONObject("userData")),
                        map(item.optJSONObject("tokens")),
                    )
                }
            } catch (error: Exception) {
                ArmbatLog.w(TAG, "accounts: unreadable ${file.name}, starting empty: $error")
                entries.clear()
            }
        }

        private fun save() {
            val list = JSONArray()
            for ((account, entry) in entries) {
                list.put(
                    JSONObject()
                        .put("name", account.name)
                        .put("type", account.type)
                        .put("password", entry.password ?: JSONObject.NULL)
                        .put("userData", JSONObject(entry.userData as Map<*, *>))
                        .put("tokens", JSONObject(entry.tokens as Map<*, *>)),
                )
            }
            file.parentFile?.mkdirs()
            // Written beside the file and renamed over it, so a process killed
            // mid-write leaves the previous accounts, not half a file.
            val next = File(file.path + ".new")
            next.writeText(list.toString())
            if (!next.renameTo(file)) {
                ArmbatLog.w(TAG, "accounts: cannot save ${file.name}")
            }
        }

        private fun map(json: JSONObject?): MutableMap<String, String> {
            val map = HashMap<String, String>()
            json?.keys()?.forEach { key -> map[key] = json.getString(key) }
            return map
        }
    }
}
