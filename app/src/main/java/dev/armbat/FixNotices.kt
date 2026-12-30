// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.net.Network
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import org.json.JSONObject

/**
 * What the phone keeps for fix notices, as files under filesDir/fixes: the
 * main process (the game's) and ":report" (the daily job, the crash report
 * screen) both write them, one file a fact, so nothing is read, changed and
 * written back by two at once.
 */
internal object FixStore {
    /** "Tell me when this game is fixed". [had] is the app's or module's version code the game failed with. */
    data class Wish(
        val packageName: String,
        val label: String,
        val version: String,
        val mode: WorksReport.Mode,
        val had: Int,
        val date: Long = System.currentTimeMillis(),
    )

    private const val LIST = "list.json"
    private const val WISH = "wish-"
    private const val CLOSED = "closed-"
    private const val TOLD = "told-"
    private const val OLD_REPORTS = "old-reports"
    private const val MODULE = "module"
    private const val RELEASE = "release-"
    private const val FETCHED = "fetched-day"

    private fun dir(context: Context) = File(context.filesDir, "fixes").apply { mkdirs() }

    private fun safe(packageName: String) = packageName.replace(Regex("[^A-Za-z0-9._]"), "_").take(150)

    /** Names one fix of one game. */
    fun mark(packageName: String, mode: WorksReport.Mode, code: Int) = "${safe(packageName)}@${mode.wire}$code"

    private fun write(file: File, text: String) {
        val fresh = File.createTempFile("new", null, file.parentFile)
        fresh.writeText(text)
        if (!fresh.renameTo(file)) {
            fresh.delete()
            throw IOException("$file not written")
        }
    }

    private fun read(file: File): String? = runCatching { file.readText() }.getOrNull()

    fun list(context: Context): List<Fix> = read(File(dir(context), LIST))?.let(FixList::parse).orEmpty()

    /** [text] has been parsed already. */
    fun saveList(context: Context, text: String) = write(File(dir(context), LIST), text)

    private fun wishFile(context: Context, packageName: String, version: String, mode: WorksReport.Mode) =
        File(dir(context), "$WISH${mode.wire}-${safe(packageName)}-${Integer.toHexString(version.hashCode())}")

    fun wish(context: Context, wish: Wish) = write(
        wishFile(context, wish.packageName, wish.version, wish.mode),
        JSONObject()
            .put("package", wish.packageName)
            .put("label", wish.label)
            .put("version", wish.version)
            .put("mode", wish.mode.wire)
            .put("had", wish.had)
            .put("date", wish.date)
            .toString(),
    )

    /** True for the one caller that removed it: who may tell the player. */
    fun unwish(context: Context, packageName: String, version: String, mode: WorksReport.Mode): Boolean =
        wishFile(context, packageName, version, mode).delete()

    fun wished(context: Context, packageName: String, version: String, mode: WorksReport.Mode): Boolean =
        wishFile(context, packageName, version, mode).isFile

    fun wishes(context: Context): List<Wish> =
        dir(context).listFiles { file -> file.name.startsWith(WISH) }.orEmpty().mapNotNull { file ->
            runCatching {
                val json = JSONObject(file.readText())
                Wish(
                    json.getString("package"),
                    json.getString("label"),
                    json.getString("version"),
                    WorksReport.Mode.entries.first { it.wire == json.getString("mode") },
                    json.getInt("had"),
                    json.getLong("date"),
                )
            }.getOrNull()
        }

    /** The fixes whose line the player closed, or played the game with. */
    fun closed(context: Context): Set<String> =
        dir(context).list().orEmpty().filter { it.startsWith(CLOSED) }.mapTo(HashSet()) { it.removePrefix(CLOSED) }

    fun close(context: Context, mark: String) {
        File(dir(context), CLOSED + mark).createNewFile()
    }

    /** True once a fix: who may post its notification. */
    fun firstTime(context: Context, mark: String): Boolean = File(dir(context), TOLD + mark).createNewFile()

    /**
     * The reports sent before this app could ask "tell me": noted on the first
     * look, so their players, who never had the box, get one line on home.
     */
    @Synchronized
    fun oldReports(context: Context): Set<String> {
        val file = File(dir(context), OLD_REPORTS)
        if (!file.isFile) {
            write(file, CrashReports.all(context).filter { it.sent != null }.joinToString("\n") { it.id })
        }
        return read(file).orEmpty().lines().filterTo(HashSet()) { it.isNotEmpty() }
    }

    private fun number(context: Context, name: String): Int = read(File(dir(context), name))?.toIntOrNull() ?: 0

    private fun setNumber(context: Context, name: String, number: Int) {
        if (number(context, name) != number) write(File(dir(context), name), number.toString())
    }

    /** The day (UTC, since 1970) on which the server last answered with the list (0: never). */
    fun fetchedDay(context: Context): Int = number(context, FETCHED)

    fun setFetchedDay(context: Context, day: Int) = setNumber(context, FETCHED, day)

    /** The installed root module's version code, as the root home last read it (0: never). */
    fun module(context: Context): Int = number(context, MODULE)

    fun setModule(context: Context, code: Int) = setNumber(context, MODULE, code)

    /** The newest published version code a check has seen (0: none). */
    fun released(context: Context, mode: WorksReport.Mode): Int = number(context, RELEASE + mode.wire)

    fun setReleased(context: Context, mode: WorksReport.Mode, code: Int) = setNumber(context, RELEASE + mode.wire, code)
}

/** The list, the player's closed lines and the versions they have, read once for a screen. */
internal class FixBoard(
    private val fixes: List<Fix>,
    private val closed: Set<String>,
    private val app: Have,
    private val module: Have,
) {
    fun find(packageName: String, version: String, mode: WorksReport.Mode, had: Int = 0): FoundFix? =
        FixList.find(fixes, packageName, version, mode, if (mode == WorksReport.Mode.APP) app else module, had)

    fun closed(packageName: String, mode: WorksReport.Mode, code: Int) = FixStore.mark(packageName, mode, code) in closed

    /** The line everyone with the game sees, until it is closed or the game was played with the fix. */
    fun line(packageName: String, version: String, mode: WorksReport.Mode): FoundFix? =
        find(packageName, version, mode)?.takeIf { !closed(packageName, mode, it.at.code) }

    companion object {
        val EMPTY = FixBoard(emptyList(), emptySet(), Have(0, 0), Have(0, 0))
    }
}

/** A fix home names: a wish that cannot be a notification, or a report from before the box. */
internal data class FixHomeLine(val packageName: String, val label: String, val mode: WorksReport.Mode, val found: FoundFix)

internal object FixNotices {
    const val CHANNEL = "game-fixes"
    private const val TAG = "fix"

    /** A tap on a notice: [MainActivity] opens this game's page. */
    const val EXTRA_PACKAGE = "dev.armbat.fix"
    const val EXTRA_MODE = "dev.armbat.fix.mode"

    /** Home shows no more than this. */
    private const val LINES = 3

    fun load(context: Context): FixBoard {
        val app = BuildConfig.VERSION_CODE
        val module = FixStore.module(context)
        return FixBoard(
            FixStore.list(context),
            FixStore.closed(context),
            Have(app, maxOf(app, FixStore.released(context, WorksReport.Mode.APP))),
            Have(module, maxOf(module, FixStore.released(context, WorksReport.Mode.MODULE))),
        )
    }

    fun allowed(context: Context): Boolean {
        val manager = context.getSystemService(NotificationManager::class.java) ?: return false
        return manager.areNotificationsEnabled() &&
            manager.getNotificationChannel(CHANNEL)?.importance != NotificationManager.IMPORTANCE_NONE
    }

    /** How a game of a report or an answer ran: the root module runs installed 32-bit apps. */
    fun modeOf(context: Context, packageName: String): WorksReport.Mode {
        val installed = FixStore.module(context) > 0 && runCatching {
            RootApps.is32Bit(context.packageManager.getApplicationInfo(packageName, 0))
        }.getOrDefault(false)
        return if (installed) WorksReport.Mode.MODULE else WorksReport.Mode.APP
    }

    /** Posts a notification for each wish whose fix is out: once a game and fix. Blocking. */
    fun tell(context: Context) {
        if (!allowed(context)) return
        val wishes = FixStore.wishes(context)
        if (wishes.isEmpty()) return
        val board = load(context)
        for (wish in wishes) {
            val found = board.find(wish.packageName, wish.version, wish.mode, wish.had) ?: continue
            if (FixStore.unwish(context, wish.packageName, wish.version, wish.mode) &&
                FixStore.firstTime(context, FixStore.mark(wish.packageName, wish.mode, found.at.code))
            ) {
                post(context, wish, found)
            }
        }
    }

    fun homeLines(context: Context, board: FixBoard): List<FixHomeLine> {
        val lines = ArrayList<FixHomeLine>()
        if (!allowed(context)) {
            for (wish in FixStore.wishes(context)) {
                board.find(wish.packageName, wish.version, wish.mode, wish.had)?.let {
                    lines += FixHomeLine(wish.packageName, wish.label, wish.mode, it)
                }
            }
        }
        val old = FixStore.oldReports(context)
        if (old.isNotEmpty()) {
            for (report in CrashReports.all(context)) {
                // A module's report does not say which module version crashed.
                if (report.id !in old || modeOf(context, report.game.packageName) != WorksReport.Mode.APP) continue
                board.find(report.game.packageName, report.game.version, WorksReport.Mode.APP, report.app.versionCode)?.let {
                    lines += FixHomeLine(report.game.packageName, report.game.label, WorksReport.Mode.APP, it)
                }
            }
        }
        return lines.filterNot { board.closed(it.packageName, it.mode, it.found.at.code) }
            .distinctBy { it.packageName to it.mode }
            .take(LINES)
    }

    /** The player closed the line of the fix [code], or went to the game from it: no notice of it later either. */
    fun close(context: Context, packageName: String, mode: WorksReport.Mode, code: Int) {
        val mark = FixStore.mark(packageName, mode, code)
        FixStore.close(context, mark)
        FixStore.firstTime(context, mark)
    }

    /** The game starts: a fix in the installed version is old news from now on. */
    fun played(context: Context, packageName: String, version: String, mode: WorksReport.Mode) {
        val found = load(context).find(packageName, version, mode)?.takeIf { it.ready } ?: return
        close(context, packageName, mode, found.at.code)
    }

    /** The player said how the game runs now: the wish is answered; a new tick makes a new one. */
    fun answered(context: Context, packageName: String, version: String, mode: WorksReport.Mode) {
        FixStore.unwish(context, packageName, version, mode)
        played(context, packageName, version, mode)
    }

    fun tip(context: Context, fix: Fix): String? =
        fix.tips[context.resources.configuration.locales[0].language] ?: fix.tips["en"]

    private fun post(context: Context, wish: FixStore.Wish, found: FoundFix) {
        val manager = context.getSystemService(NotificationManager::class.java) ?: return
        val words = AppLocale.wrap(context)
        manager.createNotificationChannel(
            NotificationChannel(CHANNEL, words.getString(R.string.fix_channel), NotificationManager.IMPORTANCE_DEFAULT),
        )
        val module = wish.mode == WorksReport.Mode.MODULE
        val text = words.getString(
            when {
                found.ready && module -> R.string.fix_notice_ready_module
                found.ready -> R.string.fix_notice_ready
                module -> R.string.fix_notice_update_module
                else -> R.string.fix_notice_update
            },
            found.at.name,
        )
        val open = Intent(context, MainActivity::class.java)
            .setAction(Intent.ACTION_MAIN)
            .addCategory(Intent.CATEGORY_LAUNCHER)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            .putExtra(EXTRA_PACKAGE, wish.packageName)
            .putExtra(EXTRA_MODE, wish.mode.wire)
        val id = wish.packageName.hashCode()
        val notification = Notification.Builder(context, CHANNEL)
            .setSmallIcon(R.drawable.ic_notification_mark)
            .setContentTitle(words.getString(R.string.fix_notice_title, wish.label))
            .setContentText(text)
            .setStyle(Notification.BigTextStyle().bigText(listOfNotNull(text, tip(words, found.fix)).joinToString("\n")))
            .setContentIntent(
                PendingIntent.getActivity(context, id, open, PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT),
            )
            .setAutoCancel(true)
            .build()
        runCatching { manager.notify(TAG, id, notification) }
    }
}

/**
 * The daily look at the published list: a job of the platform in ":report",
 * on any network. The whole file is fetched and compared here: no game name
 * and no ID leaves the phone. With "Check for updates" off it asks only while
 * a player's wish waits, since the tick asked for it.
 *
 * GitHub counts the downloads of the file, a rough number of phones a day, so
 * a phone takes it at most once a day and sends nothing of the app's own.
 */
internal object FixCheck {
    /** Beside [SelfUpdate.JOB]. */
    const val JOB = SelfUpdate.JOB + 1

    /** The one address of the list: a file of the pre-release `fixes`, which "latest" never names. */
    private const val PUBLISHED = "https://github.com/Khang5687/throwback32/releases/download/fixes/fixes.json"

    /** A debug build's test page (-Ptb32.updatesPage) serves the list too. */
    private val url: String
        get() = BuildConfig.UPDATES_PAGE.let { if (it.isEmpty()) PUBLISHED else "$it/fixes.json" }

    private const val TIMEOUT_MS = 15_000

    fun sync(context: Context) {
        val scheduler = context.getSystemService(JobScheduler::class.java) ?: return
        val job = job(context)
        // Scheduling it again would start its day over.
        if (scheduler.getPendingJob(JOB) != job) {
            scheduler.schedule(job)
        }
    }

    fun job(context: Context): JobInfo =
        JobInfo.Builder(JOB, ComponentName(context, FixCheckJob::class.java))
            .setPeriodic(UpdateRules.DAY_MS)
            .setPersisted(true)
            .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY)
            .build()

    /**
     * One day's look. Blocking. Returns what came of it, for the log; a failed
     * request is an [IOException] and leaves the kept list as it was.
     * Once the server has answered with the list, whatever follows, it is not
     * asked again on the same day. [release] asks for the newest published
     * version code.
     */
    fun run(
        context: Context,
        network: Network?,
        list: String = url,
        time: Long = System.currentTimeMillis(),
        release: (WorksReport.Mode) -> Int? = { newest(it, network) },
    ): String {
        val wishes = FixStore.wishes(context)
        if (!Updates.auto(context) && wishes.isEmpty()) return "checks are off and no game waits"
        val day = (time / UpdateRules.DAY_MS).toInt()
        if (FixStore.fetchedDay(context) == day) return "the list was fetched today"
        val text = download(list, network) { FixStore.setFetchedDay(context, day) }
        val fixes = FixList.parse(text) ?: return "the list is refused"
        FixStore.saveList(context, text)
        // A wish whose fix is in a newer version than the installed one: is that version out?
        for (mode in WorksReport.Mode.entries) {
            val installed = if (mode == WorksReport.Mode.APP) BuildConfig.VERSION_CODE else FixStore.module(context)
            val waits = wishes.any { wish ->
                wish.mode == mode && fixes.any {
                    it.about(wish.packageName, wish.version) && (it.side(mode)?.code ?: 0) > maxOf(wish.had, installed)
                }
            }
            if (waits) {
                runCatching { release(mode) }.getOrNull()?.let { FixStore.setReleased(context, mode, it) }
            }
        }
        FixNotices.tell(context)
        return "${fixes.size} fixes"
    }

    private fun newest(mode: WorksReport.Mode, network: Network?): Int? = when (mode) {
        WorksReport.Mode.MODULE -> GuestOffline.ourselves { ModuleUpdates.fetch(ModuleUpdates.UPDATE_JSON).versionCode }
        WorksReport.Mode.APP -> if (!Updates.enabled) {
            null
        } else {
            when (val status = Updates.newest(network).first) {
                is Updates.Status.Available -> status.update.code
                Updates.Status.UpToDate -> BuildConfig.VERSION_CODE
                else -> null
            }
        }
    }

    private fun download(url: String, network: Network?, answered: () -> Unit): String = GuestOffline.ourselves {
        val address = URL(url)
        val connection = (network?.openConnection(address) ?: address.openConnection()) as HttpURLConnection
        try {
            connection.connectTimeout = TIMEOUT_MS
            connection.readTimeout = TIMEOUT_MS
            if (connection.responseCode != HttpURLConnection.HTTP_OK) {
                throw IOException("HTTP ${connection.responseCode}")
            }
            // A release file comes from another host: the redirect is followed, never off https.
            if (connection.url.protocol != address.protocol) {
                throw IOException("redirected to ${connection.url.protocol}")
            }
            answered()
            // One byte more than the list may have, to tell a list that is too big.
            val bytes = ByteArray(FixList.MAX_BYTES + 1)
            var size = 0
            connection.inputStream.use { input ->
                while (size < bytes.size) {
                    val count = input.read(bytes, size, bytes.size - size)
                    if (count < 0) break
                    size += count
                }
            }
            if (size > FixList.MAX_BYTES) throw IOException("the list is too big")
            String(bytes, 0, size, Charsets.UTF_8)
        } finally {
            connection.disconnect()
        }
    }
}

class FixCheckJob : JobService() {
    override fun onStartJob(params: JobParameters): Boolean {
        Thread({
            val outcome = try {
                FixCheck.run(applicationContext, params.network)
            } catch (error: Exception) {
                "failed: $error"
            }
            ArmbatLog.i("Armbat", "fix check: $outcome")
            jobFinished(params, false)
        }, "fix-check").start()
        return true
    }

    override fun onStopJob(params: JobParameters): Boolean = false
}
