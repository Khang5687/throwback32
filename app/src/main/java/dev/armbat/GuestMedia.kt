// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import android.widget.VideoView
import java.io.File

/**
 * Video a guest plays from its own resources.
 *
 * A game names its intro as `android.resource://<package>/<id>` and hands that
 * to a VideoView. The platform's MediaPlayer opens such a URI through the
 * ContentResolver, which looks the package up in the device's package
 * manager; a guest is not installed, so the lookup fails ("No package found
 * for authority") and the view shows "Can't play this video." The archive's
 * own Resources can open the entry, so the raw resource is copied once to the
 * guest's cache and the view is given that file instead.
 *
 * [GuestDex] redirects `VideoView.setVideoPath` and `VideoView.setVideoURI`
 * here; any other URI passes through unchanged.
 */
object GuestMedia {

    @JvmStatic
    fun setVideoPath(view: VideoView, path: String?) {
        if (path == null) {
            view.setVideoPath(path)
            return
        }
        setVideoURI(view, Uri.parse(path))
    }

    @JvmStatic
    fun setVideoURI(view: VideoView, uri: Uri?) {
        view.setVideoURI(uri?.let { local(view.context, it) ?: it })
    }

    @JvmStatic
    fun setVideoURI(view: VideoView, uri: Uri?, headers: Map<String, String>?) {
        view.setVideoURI(uri?.let { local(view.context, it) ?: it }, headers)
    }

    /** A file:// copy of a guest resource URI, or null when `uri` is not one. */
    private fun local(context: Context, uri: Uri): Uri? {
        if (uri.scheme != ContentResolver.SCHEME_ANDROID_RESOURCE ||
            uri.authority != context.packageName
        ) {
            return null
        }
        val resources = context.resources
        val segments = uri.pathSegments
        val id = when (segments.size) {
            1 -> segments[0].toIntOrNull()
            2 -> resources.getIdentifier(segments[1], segments[0], context.packageName)
                .takeIf { it != 0 }
            else -> null
        }
        if (id == null) {
            ArmbatLog.w("Armbat", "media: $uri names no resource")
            return null
        }
        return try {
            val directory = File(context.cacheDir, "armbat-media")
            directory.mkdirs()
            val target = File(directory, "res-$id")
            // A stored entry reports its length; a compressed one does not,
            // and an existing copy is then taken as it is.
            val expected = runCatching {
                resources.openRawResourceFd(id)?.use { it.length }
            }.getOrNull()
            if (!target.isFile || target.length() == 0L ||
                (expected != null && expected >= 0 && target.length() != expected)
            ) {
                val partial = File(directory, "res-$id.part")
                resources.openRawResource(id).use { input ->
                    partial.outputStream().use { output -> input.copyTo(output) }
                }
                if (!partial.renameTo(target)) {
                    target.delete()
                    partial.renameTo(target)
                }
            }
            ArmbatLog.i("Armbat", "media: $uri -> ${target.path} (${target.length()} bytes)")
            Uri.fromFile(target)
        } catch (error: Exception) {
            ArmbatLog.w("Armbat", "media: $uri not readable: $error")
            null
        }
    }
}
