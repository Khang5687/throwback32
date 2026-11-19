// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ClipData
import android.content.ContentProvider
import android.content.ContentResolver
import android.content.ContentValues
import android.content.Intent
import android.content.res.AssetFileDescriptor
import android.database.Cursor
import android.net.Uri
import android.os.Binder
import android.os.Bundle
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.MediaStore
import java.io.FileNotFoundException
import java.util.concurrent.ConcurrentHashMap

/**
 * The archive's content providers as other apps reach them.
 *
 * An archive shares a file the way an installed app does: it starts another
 * app's activity (a share sheet, a viewer, the camera) with a content URI of
 * its own FileProvider and a grant. That authority exists only inside the
 * container (GuestProviders), so the other app gets "Unknown URI" or "No
 * content provider" and the share, the attachment or the photo is lost.
 *
 * When a guest activity start leaves the container, [export] rewrites every
 * URI of the archive's own authorities in the intent (its data, EXTRA_STREAM,
 * EXTRA_OUTPUT, its ClipData, and a chooser's target intent) to this provider:
 * `content://<container>.guest/<archive authority>/<path>`. The platform then
 * grants the other app access to that URI as the intent asks, and this
 * provider, which is not exported and so answers only granted URIs, opens or
 * queries the archive's provider through the guest's own resolver on the
 * container's identity, which is the identity that provider trusts.
 *
 * Only activity starts are rewritten. A URI the archive hands out otherwise
 * (a notification's sound or image, the clipboard, a broadcast) keeps its
 * authority and stays unreadable outside the container. The proxy answers
 * while the guest runs in the container's main process.
 */
class GuestUriProxy : ContentProvider() {

    override fun onCreate(): Boolean = true

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        selection: String?,
        selectionArgs: Array<out String>?,
        sortOrder: String?,
    ): Cursor? = guest(uri) { resolver, target -> resolver.query(target, projection, selection, selectionArgs, sortOrder) }

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        queryArgs: Bundle?,
        cancellationSignal: CancellationSignal?,
    ): Cursor? = guest(uri) { resolver, target -> resolver.query(target, projection, queryArgs, cancellationSignal) }

    override fun getType(uri: Uri): String? = guest(uri) { resolver, target -> resolver.getType(target) }

    override fun getStreamTypes(uri: Uri, mimeTypeFilter: String): Array<String>? =
        guest(uri) { resolver, target -> resolver.getStreamTypes(target, mimeTypeFilter) }

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor? =
        guest(uri) { resolver, target -> resolver.openFileDescriptor(target, mode) }

    override fun openAssetFile(uri: Uri, mode: String): AssetFileDescriptor? =
        guest(uri) { resolver, target -> resolver.openAssetFileDescriptor(target, mode) }

    override fun openTypedAssetFile(uri: Uri, mimeTypeFilter: String, opts: Bundle?): AssetFileDescriptor? =
        guest(uri) { resolver, target -> resolver.openTypedAssetFileDescriptor(target, mimeTypeFilter, opts) }

    override fun insert(uri: Uri, values: ContentValues?): Uri? =
        guest(uri) { resolver, target -> resolver.insert(target, values)?.let(::export) }

    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int =
        guest(uri) { resolver, target -> resolver.delete(target, selection, selectionArgs) }

    override fun update(uri: Uri, values: ContentValues?, selection: String?, selectionArgs: Array<out String>?): Int =
        guest(uri) { resolver, target -> resolver.update(target, values, selection, selectionArgs) }

    /**
     * Runs [call] on the archive's URI behind [uri] with the container's
     * identity: the caller's grant was checked by the platform before the
     * call reached this provider, and the archive's provider, unexported,
     * would refuse the caller's own uid.
     */
    private inline fun <T> guest(uri: Uri, call: (ContentResolver, Uri) -> T): T {
        val target = unwrap(uri) ?: throw FileNotFoundException("not a guest URI: $uri")
        val context = context ?: throw FileNotFoundException("$uri: provider not attached")
        if (!GuestProviders.declares(target.encodedAuthority.orEmpty())) {
            throw FileNotFoundException("$uri: no running guest provides ${target.authority}")
        }
        val identity = Binder.clearCallingIdentity()
        try {
            return call(GuestProviders.resolver(context), target)
        } finally {
            Binder.restoreCallingIdentity(identity)
        }
    }

    companion object {
        private const val TAG = "Armbat"
        val AUTHORITY = "${BuildConfig.APPLICATION_ID}.guest"
        private val reported: MutableSet<String> = ConcurrentHashMap.newKeySet()

        /** [uri] as other apps can open it, or [uri] itself when it is not the archive's. */
        fun export(uri: Uri): Uri {
            val authority = uri.encodedAuthority
            if (uri.scheme != ContentResolver.SCHEME_CONTENT || authority == null || !GuestProviders.declares(authority)) {
                return uri
            }
            if (reported.add(authority)) {
                ArmbatLog.i(TAG, "provider: content://$authority leaves the container as content://$AUTHORITY/...")
            }
            return Uri.Builder()
                .scheme(ContentResolver.SCHEME_CONTENT)
                .authority(AUTHORITY)
                .encodedPath("/" + Uri.encode(authority) + (uri.encodedPath ?: ""))
                .encodedQuery(uri.encodedQuery)
                .encodedFragment(uri.encodedFragment)
                .build()
        }

        /** The archive's URI behind a URI of this provider. */
        fun unwrap(uri: Uri): Uri? {
            if (uri.authority != AUTHORITY) {
                return null
            }
            val path = uri.encodedPath ?: return null
            val encoded = path.removePrefix("/").substringBefore('/')
            if (encoded.isEmpty()) {
                return null
            }
            return Uri.Builder()
                .scheme(ContentResolver.SCHEME_CONTENT)
                .encodedAuthority(Uri.decode(encoded))
                .encodedPath(path.removePrefix("/").removePrefix(encoded))
                .encodedQuery(uri.encodedQuery)
                .encodedFragment(uri.encodedFragment)
                .build()
        }

        /**
         * [intent] as it leaves the container: the archive's URIs in it point
         * at this provider. The guest's own intent object is not changed.
         */
        fun export(intent: Intent): Intent = runCatching { exported(intent, 0) }
            .onFailure { ArmbatLog.w(TAG, "provider: URIs of an outgoing intent not rewritten", it) }
            .getOrDefault(intent)

        @Suppress("DEPRECATION")
        private fun exported(intent: Intent, depth: Int): Intent {
            val copy = Intent(intent)
            var changed = false
            intent.data?.let { data ->
                val out = export(data)
                if (out != data) {
                    copy.setDataAndType(out, intent.type)
                    changed = true
                }
            }
            for (key in listOf(Intent.EXTRA_STREAM, MediaStore.EXTRA_OUTPUT)) {
                when (val value = intent.extras?.get(key)) {
                    is Uri -> export(value).takeIf { it != value }?.let {
                        copy.putExtra(key, it)
                        changed = true
                    }
                    is ArrayList<*> -> if (value.any { it is Uri && export(it) != it }) {
                        copy.putParcelableArrayListExtra(key, ArrayList(value.map { if (it is Uri) export(it) else it as? android.os.Parcelable }))
                        changed = true
                    }
                }
            }
            intent.clipData?.let { clip ->
                val items = (0 until clip.itemCount).map { clip.getItemAt(it) }
                if (items.any { item -> item.uri?.let { export(it) != it } == true || item.intent != null }) {
                    val rewritten = items.map { item ->
                        ClipData.Item(
                            item.text,
                            item.htmlText,
                            item.intent?.let { if (depth < 1) exported(it, depth + 1) else it },
                            item.uri?.let(::export),
                        )
                    }
                    val out = ClipData(clip.description, rewritten.first())
                    rewritten.drop(1).forEach(out::addItem)
                    copy.clipData = out
                    changed = true
                }
            }
            if (depth < 1) {
                val target = intent.extras?.get(Intent.EXTRA_INTENT) as? Intent
                if (target != null) {
                    val out = exported(target, depth + 1)
                    if (out !== target) {
                        copy.putExtra(Intent.EXTRA_INTENT, out)
                        changed = true
                    }
                }
            }
            return if (changed) copy else intent
        }
    }
}
