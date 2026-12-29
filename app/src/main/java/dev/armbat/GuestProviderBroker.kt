// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.net.Uri
import android.os.Binder
import android.os.Bundle
import android.os.Process

/**
 * How a slot process reaches the archive's content providers that the main
 * process holds ([GuestSlots.provider]).
 *
 * A slot used to bind GuestService for this, and the platform runs onBind on
 * the main thread. A guest can hold that thread: Viber's main thread waited
 * on its video-converter slot while the slot's ViberApplication waited for
 * the main process's preferences provider. Neither moved for 20 s, and the
 * platform ended the process with an ANR for GuestService. A provider's call()
 * runs on a binder thread, so the answer no longer needs the main thread.
 *
 * Not exported: only this application's own processes (the slots, and the
 * update job in ":report", which asks [busy]) can call it.
 */
class GuestProviderBroker : ContentProvider() {
    override fun onCreate(): Boolean = true

    /**
     * [METHOD] with the authority as [arg]: a bundle with the provider's
     * transport under [BINDER], or null when no guest in this process can
     * reach that provider. It can wait while another slot boots, as the
     * platform's acquireProvider waits for a provider's process.
     */
    override fun call(method: String, arg: String?, extras: Bundle?): Bundle? {
        if (method == BUSY && Binder.getCallingUid() == Process.myUid()) {
            return Bundle().apply { putBoolean(BUSY, GuestLauncher.gameOpen || ImportModel.importing) }
        }
        if (method != METHOD || arg == null || Binder.getCallingUid() != Process.myUid()) {
            return null
        }
        val binder = GuestProviders.binder(arg) ?: run {
            ArmbatLog.w(TAG, "provider broker: $arg: no guest in this process reaches it")
            return null
        }
        return Bundle().apply { putBinder(BINDER, binder) }
    }

    override fun query(uri: Uri, projection: Array<String>?, selection: String?, selectionArgs: Array<String>?, sortOrder: String?): Cursor? = null

    override fun getType(uri: Uri): String? = null

    override fun insert(uri: Uri, values: ContentValues?): Uri? = null

    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<String>?): Int = 0

    override fun update(uri: Uri, values: ContentValues?, selection: String?, selectionArgs: Array<String>?): Int = 0

    companion object {
        private const val TAG = "Armbat"
        const val METHOD = "provider"
        const val BINDER = "binder"
        private const val BUSY = "busy"
        val AUTHORITY = "${BuildConfig.APPLICATION_ID}.providers"

        /**
         * Whether the main process, which must be running, holds a game or
         * imports one (SelfUpdate, in ":report"). True without an answer.
         * Unstable: a main process that dies meanwhile does not take the
         * caller's along.
         */
        fun busy(context: Context): Boolean = runCatching {
            context.contentResolver.acquireUnstableContentProviderClient(AUTHORITY)?.use { it.call(BUSY, null, null) }
        }.getOrNull()?.getBoolean(BUSY, true) ?: true
    }
}
