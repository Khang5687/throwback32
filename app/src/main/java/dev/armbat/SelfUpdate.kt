// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.annotation.SuppressLint
import android.app.ActivityManager
import android.app.PendingIntent
import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInfo
import android.content.pm.PackageInstaller
import android.content.pm.PackageManager
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Process
import java.io.File
import java.io.IOException

/**
 * Updates that install without a tap ([Updates] finds, fetches and offers
 * them): a job of the platform, once a day, on Wi-Fi, while the phone lies
 * unused. Android 12 lets an app update itself without asking when it holds
 * UPDATE_PACKAGES_WITHOUT_USER_ACTION and the player allowed it to install
 * apps. Where that is not so, or the phone asks or refuses all the same, the
 * offer by a tap stays as it was.
 *
 * Releases only: a nightly keeps its version code, so nothing would tell a
 * newer one from an older one, and it is replaced at every push.
 *
 * The job runs in the ":report" process. The main process is the game's, and
 * a start of it begins the log again over the last run's.
 */
internal object SelfUpdate {
    const val TAG = "Armbat"

    /** Far from the small ids an archive picks: below API 34 its jobs share the container's namespace. */
    const val JOB = 0x54423332

    private const val ON = "self"
    private const val SEEN = "self_seen"

    val supported: Boolean
        get() = Updates.enabled && Updates.channel == Updates.RELEASE

    /** The switch in Settings; "Check for updates" off turns this off too ([Updates.auto]). */
    fun on(context: Context): Boolean = Updates.prefs(context).getBoolean(ON, true)

    fun setOn(context: Context, on: Boolean) {
        Updates.prefs(context).edit().putBoolean(ON, on).apply()
    }

    private fun works(context: Context) =
        supported && Updates.auto(context) && on(context) && Updates.canInstall(context)

    /** Schedules the job, or takes it away, as the switches and the permission are now. */
    fun sync(context: Context, works: Boolean = works(context)) {
        val scheduler = context.getSystemService(JobScheduler::class.java) ?: return
        if (!works) {
            scheduler.cancel(JOB)
            return
        }
        val job = job(context)
        if (scheduler.getPendingJob(JOB) != job) {
            scheduler.schedule(job)
        }
    }

    internal fun job(context: Context): JobInfo =
        JobInfo.Builder(JOB, ComponentName(context, SelfUpdateJob::class.java))
            .setPeriodic(UpdateRules.DAY_MS)
            .setPersisted(true)
            .setRequiresDeviceIdle(true)
            .setRequiresBatteryNotLow(true)
            // NETWORK_TYPE_UNMETERED, and Wi-Fi: mobile data without a limit does not count.
            .setRequiredNetwork(
                NetworkRequest.Builder()
                    .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
                    .removeCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
                    .build(),
            )
            .build()

    /** Whether home offers [update] by a tap: nothing installs it, or it should have been installed by now. */
    fun byTap(context: Context, update: Updates.Update): Boolean =
        !works(context) || UpdateRules.overdue(update, lastTry(context), System.currentTimeMillis())

    /** This version was installed without a tap, and home has not said so yet. */
    fun arrived(context: Context): Boolean =
        lastTry(context)?.code == BuildConfig.VERSION_CODE &&
            Updates.prefs(context).getInt(SEEN, 0) != BuildConfig.VERSION_CODE

    fun setSeen(context: Context) {
        Updates.prefs(context).edit().putInt(SEEN, BuildConfig.VERSION_CODE).apply()
    }

    // A file, not preferences: the job writes it in ":report" and the shell
    // reads it in the main process.
    private fun tryFile(context: Context) = File(context.noBackupFilesDir, "self-update")

    fun lastTry(context: Context): UpdateRules.Try? =
        runCatching { UpdateRules.Try.read(tryFile(context).readText()) }.getOrNull()

    fun setLastTry(context: Context, last: UpdateRules.Try) {
        val file = tryFile(context)
        val fresh = File(file.path + ".new")
        fresh.writeText(last.write())
        if (!fresh.renameTo(file)) throw IOException("$file not written")
    }

    /**
     * Why the app may not be replaced now, or null: its process would end, and
     * with it a game that is open, one that waits behind the library or behind
     * other apps, or an import. The main process knows ([GuestProviderBroker]),
     * and is only asked while it runs, so the question never starts it. No
     * answer counts as a game.
     */
    fun inUse(context: Context): String? {
        val processes = context.getSystemService(ActivityManager::class.java)?.runningAppProcesses.orEmpty()
        if (processes.none { it.pid == Process.myPid() }) {
            return "Android does not list our processes"
        }
        val own = context.packageName
        if (processes.any { it.processName.startsWith("$own:slot") && it.importance < CACHED }) {
            return "a game's service runs"
        }
        val main = processes.firstOrNull { it.processName == own } ?: return null
        if (main.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE) {
            return "the app is in use"
        }
        return if (GuestProviderBroker.busy(context)) "a game is open" else null
    }

    private const val CACHED = ActivityManager.RunningAppProcessInfo.IMPORTANCE_CACHED
}

/**
 * One try to install the newest release without a tap. Each thing that can
 * change while the file is on its way is asked again right before the file is
 * handed over: the release itself (a bad one is pulled within its first day),
 * the switches, the network and the games.
 */
internal class UpdateRun(private val phone: Phone) {
    /** What a run asks of the phone and of GitHub. */
    interface Phone {
        val installed: Long
        var last: UpdateRules.Try?

        /** Why nothing may be installed now, or null. */
        fun holds(): String?

        /** GitHub's newest release against this build, and GitHub's own time (0: not told). */
        fun newest(): Pair<Updates.Status, Long>

        fun download(update: Updates.Update): File

        /** Why [file] is not the update of this app it should be, or null. */
        fun refuses(file: File, update: Updates.Update): String?

        /** Copies [file] into an install session of Android's. */
        fun stage(file: File): Staged

        /** Deletes what was downloaded. */
        fun clear()
    }

    interface Staged {
        fun commit()
        fun abandon()
    }

    private class Held(reason: String) : Exception(reason)

    /** What came of it, for the log. An [IOException] is a failed request or download. */
    fun go(): String = try {
        go(offer())
    } catch (held: Held) {
        "not now: ${held.message}"
    }

    private fun go(offered: Pair<Updates.Update, Long>): String {
        val (update, start) = offered
        val file = phone.download(update)
        phone.refuses(file, update)?.let { reason ->
            tried(update, start)
            phone.clear()
            throw Held("the file is refused: $reason")
        }
        val staged = phone.stage(file)
        try {
            val (again, now) = offer()
            if (again != update) {
                throw Held("another build took its place")
            }
            // Written first: Android ends this process with the install.
            tried(update, now)
            staged.commit()
        } catch (error: Throwable) {
            staged.abandon()
            throw error
        }
        return "${update.version} handed to Android"
    }

    private fun tried(update: Updates.Update, now: Long) {
        val code = checkNotNull(update.code)
        phone.last = UpdateRules.Try(code, now, 1 + (phone.last?.takeIf { it.code == code }?.count ?: 0))
    }

    /** The release that may be installed now, and GitHub's time. */
    private fun offer(): Pair<Updates.Update, Long> {
        val (status, now) = phone.newest()
        val update = when (status) {
            is Updates.Status.Available -> status.update
            Updates.Status.UpToDate -> {
                phone.clear()
                throw Held("no newer release")
            }
            else -> throw Held("$status")
        }
        (UpdateRules.holds(update, phone.installed, phone.last, now) ?: phone.holds())?.let { throw Held(it) }
        return update to now
    }
}

/** The phone a run works on; [stopped] tells that Android took the job's time away. */
internal class ThisPhone(
    private val context: Context,
    private val network: Network?,
    private val stopped: () -> Boolean,
) : UpdateRun.Phone {
    private val packages = context.packageManager
    private val installer = packages.packageInstaller

    override val installed: Long get() = own(0).longVersionCode

    override var last: UpdateRules.Try?
        get() = SelfUpdate.lastTry(context)
        set(value) = SelfUpdate.setLastTry(context, checkNotNull(value))

    override fun holds(): String? = when {
        stopped() -> "Android stopped the job"
        !Updates.auto(context) || !SelfUpdate.on(context) -> "turned off"
        !Updates.canInstall(context) -> "the player has not allowed installs"
        !wifi() -> "no Wi-Fi"
        else -> SelfUpdate.inUse(context)
    }

    private fun wifi(): Boolean {
        val connectivity = context.getSystemService(ConnectivityManager::class.java) ?: return false
        val now = connectivity.getNetworkCapabilities(network ?: connectivity.activeNetwork) ?: return false
        return now.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) &&
            now.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
    }

    override fun newest() = Updates.newest(network)

    override fun download(update: Updates.Update): File = Updates.fetchFile(context, update, network) {
        if (stopped()) throw IOException("Android stopped the job")
    }

    override fun refuses(file: File, update: Updates.Update): String? {
        val archive = packages.getPackageArchiveInfo(file.path, PackageManager.GET_SIGNING_CERTIFICATES)
            ?: return "not an app"
        return UpdateRules.refuses(identity(archive), identity(own(PackageManager.GET_SIGNING_CERTIFICATES)), update.code)
    }

    private fun own(flags: Int): PackageInfo = packages.getPackageInfo(context.packageName, flags)

    private fun identity(info: PackageInfo) = UpdateRules.Apk(
        info.packageName,
        info.longVersionCode,
        info.signingInfo?.apkContentsSigners.orEmpty().map { it.toCharsString() }.toSet(),
    )

    @SuppressLint("RequestInstallPackagesPolicy")
    override fun stage(file: File): UpdateRun.Staged {
        // What a run that was killed left behind.
        installer.mySessions.forEach { runCatching { installer.abandonSession(it.sessionId) } }
        val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL).apply {
            setAppPackageName(context.packageName)
            setSize(file.length())
            setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED)
        }
        val id = installer.createSession(params)
        val staged = object : UpdateRun.Staged {
            override fun commit() = installer.openSession(id).use { it.commit(result(id)) }
            override fun abandon() {
                runCatching { installer.abandonSession(id) }
            }
        }
        try {
            installer.openSession(id).use { session ->
                session.openWrite("base.apk", 0, file.length()).use { output ->
                    file.inputStream().use { it.copyTo(output) }
                    session.fsync(output)
                }
            }
        } catch (error: Throwable) {
            staged.abandon()
            throw error
        }
        return staged
    }

    // Mutable: Android adds the outcome to it.
    private fun result(session: Int) = PendingIntent.getBroadcast(
        context,
        session,
        Intent(context, SelfUpdateResult::class.java),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE,
    ).intentSender

    override fun clear() {
        Updates.directory(context).deleteRecursively()
    }
}

/** The daily job ([SelfUpdate.job]). */
@SuppressLint("SpecifyJobSchedulerIdRange")
class SelfUpdateJob : JobService() {
    private class Run {
        @Volatile
        var stopped = false
    }

    private var running: Run? = null

    override fun onStartJob(params: JobParameters): Boolean {
        val run = Run()
        running = run
        Thread({
            val outcome = try {
                UpdateRun(ThisPhone(applicationContext, params.network) { run.stopped }).go()
            } catch (error: Exception) {
                "failed: $error"
            }
            ArmbatLog.i(SelfUpdate.TAG, "self-update: $outcome")
            jobFinished(params, false)
        }, "self-update").start()
        return true
    }

    /** The phone is in use again, or the Wi-Fi went: the next day's run starts over. */
    override fun onStopJob(params: JobParameters): Boolean {
        running?.stopped = true
        return false
    }
}

/**
 * What Android made of the install. There is nothing to do after a failure:
 * the version that was tried is not the one that runs, so home offers it by a
 * tap ([UpdateRules.overdue]). A success usually ends this process first.
 */
class SelfUpdateResult : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)
        val message = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE)
        ArmbatLog.i(SelfUpdate.TAG, "self-update: Android answers $status $message")
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            // Nobody is there to ask, and the question may not open from here.
            val session = intent.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1)
            runCatching { context.packageManager.packageInstaller.abandonSession(session) }
        }
    }
}
