// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.app.job.JobInfo
import android.app.job.JobScheduler
import android.app.job.JobWorkItem
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.os.Build
import android.os.PersistableBundle
import java.util.concurrent.ConcurrentHashMap

/**
 * The job scheduler the archive sees.
 *
 * An archive is not installed, so the platform has no record of the job
 * services its manifest declares, and the real scheduler throws
 * IllegalArgumentException ("Tried to schedule job for non-existent
 * component") at every job that names one.
 *
 * A job for one of the archive's job services that runs in the archive's
 * main process is scheduled with the platform for the container's
 * [GuestJobService] instead, with the same id, constraints and extras plus
 * the name of the archive's service. When the platform runs it, GuestJobService
 * hands the platform's call to the archive's service in this process, so the
 * service's onStartJob, jobFinished, dequeueWork and onStopJob talk to the
 * platform as an installed app's do. Pending jobs read back with the
 * archive's service and extras, so WorkManager's reconciliation finds its own.
 *
 * Each guest's jobs live in their own platform namespace (API 34), so one
 * guest's cancelAll leaves another's alone. What differs from a device:
 * - a job only runs while the guest's main process runs; one that comes due
 *   otherwise ends at once, unfinished, and its owner schedules it again at
 *   its next start (WorkManager does);
 * - persisted jobs are not kept across a reboot, because the guest does not
 *   start at boot; user-initiated jobs need a permission the container has
 *   not got and run as regular jobs;
 * - a job service declared in another process is refused (RESULT_FAILURE, the
 *   documented answer for a job that cannot be scheduled), because its
 *   process would be a slot that may not run when the job comes due.
 */
internal class GuestJobScheduler private constructor(
    private val guest: Context,
    private val guestPackage: String,
    private val jobNamespace: String?,
) : JobScheduler() {

    constructor(guest: Context, guestPackage: String) : this(guest, guestPackage, null)

    // The container's scheduler, in this guest's namespace.
    private val platform: JobScheduler by lazy {
        val scheduler = platformScheduler()
        if (Build.VERSION.SDK_INT >= 34) scheduler.forNamespace(platformNamespace(jobNamespace)) else scheduler
    }

    override fun schedule(job: JobInfo): Int {
        val routed = route(job, "schedule") ?: return RESULT_FAILURE
        return platform.schedule(routed)
    }

    override fun enqueue(job: JobInfo, work: JobWorkItem): Int {
        val routed = route(job, "enqueue") ?: return RESULT_FAILURE
        return platform.enqueue(routed, work)
    }

    override fun cancel(jobId: Int) = platform.cancel(jobId)

    override fun cancelAll() {
        if (Build.VERSION.SDK_INT >= 34) {
            platform.cancelAll()
        } else {
            // One namespace for the whole container: other archives' jobs and
            // the container's own (SelfUpdate) are in it too.
            platform.allPendingJobs.filter { it.extras.getString(EXTRA_PACKAGE) == guestPackage }
                .forEach { platform.cancel(it.id) }
        }
    }

    override fun cancelInAllNamespaces() {
        if (Build.VERSION.SDK_INT >= 34) {
            platformScheduler().pendingJobsInAllNamespaces.keys
                .filter { it != null && isOwn(it) }
                .forEach { platformScheduler().forNamespace(it!!).cancelAll() }
        } else {
            cancelAll()
        }
    }

    override fun getAllPendingJobs(): List<JobInfo> = platform.allPendingJobs.mapNotNull(::guestView)

    override fun getPendingJob(jobId: Int): JobInfo? = platform.getPendingJob(jobId)?.let(::guestView)

    override fun getPendingJobsInAllNamespaces(): Map<String, List<JobInfo>> {
        // The platform names the default namespace null.
        val pending: Map<String?, List<JobInfo>> = if (Build.VERSION.SDK_INT < 34) {
            mapOf(null to allPendingJobs)
        } else {
            platformScheduler().pendingJobsInAllNamespaces
                .filterKeys { it != null && isOwn(it) }
                .map { (namespace, jobs) ->
                    val own = namespace!!.removePrefix(prefix()).takeIf { it.isNotEmpty() }?.substring(1)
                    own to jobs.mapNotNull(::guestView)
                }
                .toMap()
        }
        @Suppress("UNCHECKED_CAST")
        return pending as Map<String, List<JobInfo>>
    }

    override fun getPendingJobReason(jobId: Int): Int = platform.getPendingJobReason(jobId)

    override fun getPendingJobReasons(jobId: Int): IntArray = platform.getPendingJobReasons(jobId)

    override fun canRunUserInitiatedJobs(): Boolean = false

    override fun forNamespace(namespace: String): JobScheduler = GuestJobScheduler(guest, guestPackage, namespace)

    override fun getNamespace(): String? = jobNamespace

    // The container context the guest's context wraps: asking the guest's own
    // context would answer this scheduler again.
    private fun platformScheduler(): JobScheduler {
        val host = (guest as? ContextWrapper)?.baseContext ?: guest
        return host.getSystemService(JobScheduler::class.java)
    }

    private fun prefix() = "$NAMESPACE_PREFIX$guestPackage"

    private fun platformNamespace(namespace: String?) = prefix() + (namespace?.let { "/$it" } ?: "")

    // No package name has a slash in it, so no other archive's begins like this.
    private fun isOwn(namespace: String) = namespace == prefix() || namespace.startsWith(prefix() + "/")

    /** The platform job for [job], or null (logged once per service) when it cannot run here. */
    private fun route(job: JobInfo, call: String): JobInfo? {
        val service = job.service
        val process = if (service.packageName == guestPackage) {
            runCatching { guest.packageManager.getServiceInfo(service, 0).processName }.getOrNull()
        } else {
            null
        }
        if (process != guestPackage) {
            if (logged.add(service.className)) {
                ArmbatLog.i(
                    TAG,
                    "JobScheduler.$call refused for $guestPackage: ${service.flattenToShortString()} " +
                        (if (process == null) "is not one of its job services" else "runs in process $process") +
                        " (job ${job.id}); further jobs for it are refused silently",
                )
            }
            return null
        }
        val extras = PersistableBundle(job.extras)
        extras.putString(EXTRA_PACKAGE, guestPackage)
        extras.putString(EXTRA_SERVICE, service.className)
        val dropped = ArrayList<String>()
        val routed = copy(job, ComponentName(BuildConfig.APPLICATION_ID, GuestJobService::class.java.name), extras, dropped)
        if (logged.add("route:${service.className}")) {
            ArmbatLog.i(
                TAG,
                "JobScheduler.$call for $guestPackage: ${service.className} jobs run through the container" +
                    if (dropped.isEmpty()) "" else " (dropped: ${dropped.joinToString(", ")})",
            )
        }
        return routed
    }

    /** A platform job as the guest scheduled it, or null for one that is not this guest's. */
    private fun guestView(job: JobInfo): JobInfo? {
        val extras = job.extras
        if (extras.getString(EXTRA_PACKAGE) != guestPackage) {
            return null
        }
        val service = extras.getString(EXTRA_SERVICE) ?: return null
        val own = PersistableBundle(extras)
        own.remove(EXTRA_PACKAGE)
        own.remove(EXTRA_SERVICE)
        return runCatching { copy(job, ComponentName(guestPackage, service), own, ArrayList()) }.getOrNull()
    }

    companion object {
        private const val TAG = "Armbat"
        private const val NAMESPACE_PREFIX = "guest."
        const val EXTRA_PACKAGE = "dev.armbat.job.PACKAGE"
        const val EXTRA_SERVICE = "dev.armbat.job.SERVICE"
        private val logged: MutableSet<String> = ConcurrentHashMap.newKeySet()

        /** The guest Application of the guest's main process, while it runs in this process. */
        @Volatile
        var running: Application? = null
            private set

        /** Called for every guest process's Application; only the main process runs jobs. */
        fun attach(application: Application, process: String) {
            if (process == application.packageName) {
                running = application
            }
        }

        /**
         * [job] with [service] and [extras]: every constraint the public
         * builder takes. Persisted and user-initiated are not kept (see the
         * class comment) and named in [dropped].
         */
        @Suppress("DEPRECATION")
        private fun copy(
            job: JobInfo,
            service: ComponentName,
            extras: PersistableBundle,
            dropped: MutableList<String>,
        ): JobInfo {
            val builder = JobInfo.Builder(job.id, service)
                .setExtras(extras)
                .setTransientExtras(job.transientExtras)
                .setRequiresCharging(job.isRequireCharging)
                .setRequiresDeviceIdle(job.isRequireDeviceIdle)
                .setRequiresBatteryNotLow(job.isRequireBatteryNotLow)
                .setRequiresStorageNotLow(job.isRequireStorageNotLow)
                .setImportantWhileForeground(job.isImportantWhileForeground)
                .setPrefetch(job.isPrefetch)
                .setExpedited(job.isExpedited)
            if (Build.VERSION.SDK_INT >= 33) {
                builder.setPriority(job.priority)
            }
            job.clipData?.let { builder.setClipData(it, job.clipGrantFlags) }
            job.requiredNetwork?.let { builder.setRequiredNetwork(it) }
            builder.setEstimatedNetworkBytes(job.estimatedNetworkDownloadBytes, job.estimatedNetworkUploadBytes)
            if (Build.VERSION.SDK_INT >= 34 && job.minimumNetworkChunkBytes != JobInfo.NETWORK_BYTES_UNKNOWN.toLong()) {
                builder.setMinimumNetworkChunkBytes(job.minimumNetworkChunkBytes)
            }
            job.triggerContentUris?.let { uris ->
                uris.forEach(builder::addTriggerContentUri)
                if (job.triggerContentUpdateDelay >= 0) builder.setTriggerContentUpdateDelay(job.triggerContentUpdateDelay)
                if (job.triggerContentMaxDelay >= 0) builder.setTriggerContentMaxDelay(job.triggerContentMaxDelay)
            }
            if (job.isPeriodic) {
                builder.setPeriodic(job.intervalMillis, job.flexMillis)
            } else {
                // A deadline of 0 is how a job without constraints asks to
                // run now (WorkManager's), so the hidden flags say whether
                // either was set, not the values.
                if (hidden(job, "hasEarlyConstraint", job.minLatencyMillis > 0)) {
                    builder.setMinimumLatency(job.minLatencyMillis)
                }
                if (hidden(job, "hasLateConstraint", job.maxExecutionDelayMillis > 0)) {
                    builder.setOverrideDeadline(job.maxExecutionDelayMillis)
                }
            }
            if (!job.isRequireDeviceIdle) {
                builder.setBackoffCriteria(job.initialBackoffMillis, job.backoffPolicy)
            }
            if (job.isPersisted) {
                dropped += "persisted"
            }
            if (Build.VERSION.SDK_INT >= 34 && job.isUserInitiated) {
                dropped += "user-initiated"
            }
            return builder.build()
        }

        private fun hidden(job: JobInfo, name: String, otherwise: Boolean): Boolean =
            runCatching { JobInfo::class.java.getMethod(name).invoke(job) as Boolean }.getOrDefault(otherwise)
    }
}
