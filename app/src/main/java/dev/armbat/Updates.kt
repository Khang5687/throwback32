// Modified for Throwback32: updates come from the Throwback32 repository, and only the release package (BuildConfig.RELEASE_APPLICATION_ID, dev.throwback32 unless the build named another) offers them.
// Also: the launch check asks GitHub at most once a day and keeps its answer across starts (a tap in Settings still asks now); Settings can turn the launch check off. SelfUpdate installs a release without a tap: a build's version code and the time it was published are read too, and requests can be held to one network.
package dev.armbat

import android.content.Context
import android.content.Intent
import android.net.Network
import android.net.Uri
import android.provider.Settings
import androidx.core.content.FileProvider
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.time.Instant
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONObject

/**
 * Where a newer build of the container comes from.
 *
 * The two channels are published from the same repository but are not
 * interchangeable: a release follows the newest version tag, a nightly follows
 * the `nightly` pre-release, whose asset is overwritten on every push. An
 * installed APK therefore stays on the channel it was built for, and a phone
 * that deliberately runs nightlies is never walked back to a release rule.
 *
 * The check runs on the launcher's own network stack, not through the guest: it
 * is the container asking about itself, and a guest must never see this traffic.
 */
object Updates {

    const val RELEASE = "release"
    const val NIGHTLY = "nightly"

    private const val REPO = "Khang5687/throwback32"
    // A debug build can be pointed at a test page (-Ptb32.updatesPage).
    private val API = BuildConfig.UPDATES_PAGE.ifEmpty { "https://api.github.com/repos/$REPO/releases" }
    private val FILES = BuildConfig.UPDATES_PAGE.ifEmpty { "https://github.com/$REPO/releases/download" }

    private const val NIGHTLY_TAG = "nightly"
    private const val TIMEOUT_MS = 15_000

    private const val PREFS = "updates"
    private const val AUTO = "auto"
    private const val CHECKED_AT = "checked_at"
    private const val CHECKED_BY = "checked_by"
    private const val OFFER = "offer"
    private const val FAILED = "failed"

    /** What is new in this version. */
    const val NOTES = "https://github.com/$REPO/releases/tag/v${BuildConfig.VERSION_NAME}"

    /** The channel this APK was built for; set by the workflow, see build.gradle.kts. */
    val channel: String
        get() = BuildConfig.CHANNEL

    /**
     * Whether this package can update itself at all. The debug build installs
     * beside the release one under another package name; an offer to replace
     * the release package from there would only end in a signature error, so it
     * is not made.
     */
    val enabled: Boolean
        get() = BuildConfig.APPLICATION_ID == BuildConfig.RELEASE_APPLICATION_ID

    data class Update(
        /** The version to show: a release's tag, or a nightly's commit. */
        val version: String,
        val assetName: String,
        val url: String,
        val size: Long,
        /** `sha256:...` when the API reports the asset hash. */
        val digest: String?,
        /** The version code in the asset's name. */
        val code: Int? = null,
        /** When this file went out, by GitHub's clock (0: not told). */
        val published: Long = 0L,
    )

    sealed interface Status {
        data object Idle : Status
        data object Checking : Status
        data object UpToDate : Status
        data class Available(val update: Update) : Status
        data class Failed(val reason: String) : Status
    }

    /**
     * One question at a time: two checks launched together would both miss the
     * cache and spend two of the hour's requests on the same answer.
     */
    private val asking = Mutex()

    /** Whether a start of the launcher asks for updates (Settings; on unless turned off). */
    fun auto(context: Context): Boolean = prefs(context).getBoolean(AUTO, true)

    fun setAuto(context: Context, on: Boolean) {
        prefs(context).edit().putBoolean(AUTO, on).apply()
    }

    /**
     * Asks GitHub for the newest build of this channel.
     *
     * Without [fresh] (a start of the launcher) GitHub is asked at most once a
     * day: the answer is kept across starts, and a failed request counts as
     * the day's question too. A tap in Settings passes [fresh] and always asks.
     * A kept answer is only reused by the build that got it: after an update
     * the old offer would name the installed version.
     */
    suspend fun check(context: Context, fresh: Boolean): Status = asking.withLock {
        val prefs = prefs(context)
        val now = System.currentTimeMillis()
        if (!fresh && prefs.getString(CHECKED_BY, null) == thisBuild &&
            // How long a launch reuses the last answer before GitHub is asked again.
            !UpdateRules.due(prefs.getLong(CHECKED_AT, 0L), now, UpdateRules.DAY_MS)
        ) {
            return@withLock kept(prefs.getString(OFFER, null), prefs.getBoolean(FAILED, false))
        }
        val result = withContext(Dispatchers.IO) {
            runCatching { newest(null).first }.getOrElse { error ->
                ArmbatLog.w("Armbat", "update check failed: ${error.message}")
                Status.Failed(error.message ?: error.javaClass.simpleName)
            }
        }
        ArmbatLog.i("Armbat", "update check: $channel -> $result")
        prefs.edit().apply {
            putLong(CHECKED_AT, now)
            putString(CHECKED_BY, thisBuild)
            putBoolean(FAILED, result is Status.Failed)
            when (result) {
                is Status.Available -> putString(OFFER, toJson(result.update))
                Status.UpToDate -> remove(OFFER)
                else -> Unit
            }
        }.apply()
        result
    }

    private val thisBuild: String
        get() = "${BuildConfig.VERSION_CODE}:${BuildConfig.BUILD_ID}"

    // Written by the main process only. SelfUpdate's job reads the switches in
    // ":report", which can outlive a change of theirs; turning one off also
    // takes the job away (SelfUpdate.sync).
    internal fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    /** The kept answer: the offer, else "tap to check" after a failed question, else up to date. */
    private fun kept(json: String?, failed: Boolean): Status {
        val update = json?.let { runCatching { fromJson(JSONObject(it)) }.getOrNull() }
        return when {
            update != null -> Status.Available(update)
            failed -> Status.Idle
            else -> Status.UpToDate
        }
    }

    private fun toJson(update: Update): String = JSONObject()
        .put("version", update.version)
        .put("assetName", update.assetName)
        .put("url", update.url)
        .put("size", update.size)
        .put("digest", update.digest ?: "")
        .put("code", update.code ?: 0)
        .put("published", update.published)
        .toString()

    private fun fromJson(json: JSONObject) = Update(
        version = json.getString("version"),
        assetName = json.getString("assetName"),
        url = json.getString("url"),
        size = json.getLong("size"),
        digest = json.optString("digest").takeIf { it.isNotEmpty() },
        code = json.optInt("code").takeIf { it > 0 },
        published = json.optLong("published"),
    )

    /**
     * Downloads the new build into the cache and verifies it against the size
     * and hash the API reported, so a truncated or substituted file never
     * reaches the installer.
     *
     * A verified copy from an earlier attempt is reused: the download is tens of
     * megabytes, and the platform sends the user to its own switch to allow
     * installs before the file is opened, which used to throw the work away and
     * start it again from the first byte.
     */
    suspend fun download(
        context: Context,
        update: Update,
        onProgress: (Int) -> Unit,
    ): File = withContext(Dispatchers.IO) { fetchFile(context, update, null, onProgress) }

    /** [download] on this thread, over [network] when one is given. */
    internal fun fetchFile(context: Context, update: Update, network: Network?, onProgress: (Int) -> Unit): File =
        GuestOffline.ourselves { download(directory(context), update, network, onProgress) }

    internal fun directory(context: Context) = File(context.cacheDir, "updates")

    /** Whether [url] is a file on our own release page, over https. */
    internal fun ours(url: String): Boolean = url.startsWith("$FILES/")

    private fun download(directory: File, update: Update, network: Network?, onProgress: (Int) -> Unit): File {
        directory.mkdirs()
        val target = File(directory, update.assetName)
        if (target.isFile) {
            // A file from an earlier offer is only good when it is the exact
            // asset: a newer nightly keeps the name and changes the hash.
            if (runCatching { verify(target, update) }.isSuccess) {
                onProgress(100)
                return target
            }
            target.delete()
        }
        directory.listFiles()?.forEach { if (it != target) it.delete() }
        val connection = open(update.url, network, api = false)
        return try {
            if (connection.responseCode != HttpURLConnection.HTTP_OK) {
                throw IOException("HTTP ${connection.responseCode}")
            }
            val total = connection.contentLengthLong.takeIf { it > 0 } ?: update.size
            var read = 0L
            var reported = -1
            connection.inputStream.use { input ->
                target.outputStream().use { output ->
                    val buffer = ByteArray(64 * 1024)
                    while (true) {
                        val count = input.read(buffer)
                        if (count < 0) break
                        output.write(buffer, 0, count)
                        read += count
                        val percent = if (total > 0L) ((read * 100) / total).toInt() else 0
                        if (percent != reported) {
                            reported = percent
                            onProgress(percent)
                        }
                    }
                }
            }
            verify(target, update)
            target
        } catch (error: Throwable) {
            target.delete()
            throw error
        } finally {
            connection.disconnect()
        }
    }

    /**
     * Hands the downloaded archive to the platform installer. Returns false when
     * the platform has not been told to allow installs from this application;
     * the caller sends the user to that switch and offers the same file again.
     */
    fun install(context: Context, file: File): Boolean {
        if (!canInstall(context)) {
            return false
        }
        val uri = FileProvider.getUriForFile(
            context,
            "${BuildConfig.APPLICATION_ID}.files",
            file,
        )
        val intent = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        context.startActivity(intent)
        return true
    }

    /** Whether the platform lets this application open its installer at all. */
    fun canInstall(context: Context): Boolean =
        context.packageManager.canRequestPackageInstalls()

    /** Opens the system switch that lets this application install packages. */
    fun requestInstallPermission(context: Context) {
        val intent = Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES)
            .setData(Uri.parse("package:${BuildConfig.APPLICATION_ID}"))
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        runCatching { context.startActivity(intent) }.onFailure {
            ArmbatLog.w("Armbat", "no unknown-sources screen: ${it.message}")
        }
    }

    /** The newest build of this channel against this one, and GitHub's own time (0: not told). */
    internal fun newest(network: Network?): Pair<Status, Long> {
        val (text, now) = GuestOffline.ourselves {
            fetch(if (channel == NIGHTLY) "tags/$NIGHTLY_TAG" else "latest", network)
        }
        return read(text) to now
    }

    /** What the release [text] describes means for this build. */
    internal fun read(text: String): Status {
        val release = parse(text)
        val asset = release.assets.firstOrNull { it.name.endsWith(".apk") }
            ?: return Status.Failed("no apk asset in ${release.tag}")
        return if (channel == NIGHTLY) nightly(release, asset) else stable(release, asset)
    }

    private fun stable(release: Release, asset: Asset): Status {
        val version = release.tag.removePrefix("v")
        val remoteCode = UpdateRules.versionCode(asset.name)
        val newer = if (remoteCode != null) {
            remoteCode > BuildConfig.VERSION_CODE
        } else {
            UpdateRules.compareVersions(version, BuildConfig.VERSION_NAME) > 0
        }
        if (!newer) return Status.UpToDate
        return Status.Available(
            Update(
                version = version,
                assetName = asset.name,
                url = asset.url,
                size = asset.size,
                digest = asset.digest,
                code = remoteCode,
                published = if (release.published > 0L) maxOf(release.published, asset.updated) else 0L,
            ),
        )
    }

    /**
     * A nightly has no version of its own, and its asset name is the same
     * forever, so the commit in the notes is what makes one build different from
     * the next.
     *
     * A nightly published before the notes carried that line is offered all the
     * same: it is newer than anything this check could have been built from, and
     * the one copy it costs the user carries the marker.
     */
    private fun nightly(release: Release, asset: Asset): Status {
        val remote = UpdateRules.buildId(release.notes)
        if (remote != null && UpdateRules.sameBuild(BuildConfig.BUILD_ID, remote)) {
            return Status.UpToDate
        }
        return Status.Available(
            Update(
                version = remote?.take(7) ?: release.tag,
                assetName = asset.name,
                url = asset.url,
                size = asset.size,
                digest = asset.digest,
            ),
        )
    }

    private class Asset(
        val name: String,
        val url: String,
        val size: Long,
        val digest: String?,
        /** A file put in the place of another one is as old as itself, not as the release. */
        val updated: Long,
    )

    private class Release(val tag: String, val notes: String, val published: Long, val assets: List<Asset>)

    private fun time(text: String): Long = runCatching { Instant.parse(text).toEpochMilli() }.getOrDefault(0L)

    /** GitHub's answer, and the time it was given. */
    private fun fetch(path: String, network: Network?): Pair<String, Long> {
        val connection = open("$API/$path", network)
        try {
            if (connection.responseCode != HttpURLConnection.HTTP_OK) {
                throw IOException("HTTP ${connection.responseCode}")
            }
            return connection.inputStream.bufferedReader().use { it.readText() } to connection.date
        } finally {
            connection.disconnect()
        }
    }

    private fun parse(text: String): Release {
        val json = JSONObject(text)
        val assets = json.optJSONArray("assets").let { array ->
            if (array == null) {
                emptyList()
            } else {
                (0 until array.length()).mapNotNull { index ->
                    val asset = array.optJSONObject(index) ?: return@mapNotNull null
                    Asset(
                        name = asset.optString("name"),
                        url = asset.optString("browser_download_url"),
                        size = asset.optLong("size"),
                        // Older responses carry no digest; the download is
                        // then checked by size alone.
                        digest = asset.optString("digest")
                            .takeIf { it.startsWith("sha256:") },
                        updated = time(asset.optString("updated_at")),
                    )
                }
            }
        }
        return Release(
            tag = json.optString("tag_name"),
            notes = json.optString("body"),
            published = time(json.optString("published_at")),
            assets = assets,
        )
    }

    private fun open(url: String, network: Network?, api: Boolean = true): HttpURLConnection =
        ((network?.openConnection(URL(url)) ?: URL(url).openConnection()) as HttpURLConnection).apply {
            connectTimeout = TIMEOUT_MS
            readTimeout = TIMEOUT_MS
            instanceFollowRedirects = true
            // GitHub answers a request without a user agent with 403.
            setRequestProperty("User-Agent", "Armbat/${BuildConfig.VERSION_NAME}")
            if (api) {
                setRequestProperty("Accept", "application/vnd.github+json")
            }
        }

    private fun verify(file: File, update: Update) {
        if (update.size > 0 && file.length() != update.size) {
            throw IOException("size ${file.length()}, expected ${update.size}")
        }
        val expected = update.digest?.substringAfter(':')?.takeIf { it.isNotEmpty() } ?: return
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(64 * 1024)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        val actual = digest.digest().joinToString("") { "%02x".format(it) }
        if (!actual.equals(expected, ignoreCase = true)) {
            throw IOException("digest $actual, expected $expected")
        }
    }
}
