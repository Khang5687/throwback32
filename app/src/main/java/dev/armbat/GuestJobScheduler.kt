// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.job.JobInfo
import android.app.job.JobScheduler
import android.app.job.JobWorkItem
import java.util.concurrent.ConcurrentHashMap

/**
 * The job scheduler the archive sees.
 *
 * An archive is not installed, so the platform has no record of the job
 * services its manifest declares, and the real scheduler throws
 * IllegalArgumentException ("Tried to schedule job for non-existent
 * component") at every job that names one. Every job an archive schedules
 * names its own service, so none of them can be run by the platform.
 *
 * This scheduler answers RESULT_FAILURE instead, the documented answer for a
 * job that cannot be scheduled, which callers handle without an exception
 * (WorkManager logs "Unable to schedule work" and keeps the work; its
 * in-process scheduler still runs work that has no constraints). Nothing is
 * recorded, so no job is ever pending: the jobs do not run in this container,
 * and the scheduler says so rather than pretending otherwise.
 *
 * Namespaces (API 34) are answered too, because the base class throws "Not
 * implemented" from them and WorkManager asks for its own namespace first.
 */
internal class GuestJobScheduler private constructor(
    private val guestPackage: String,
    private val jobNamespace: String?,
) : JobScheduler() {

    constructor(guestPackage: String) : this(guestPackage, null)

    override fun schedule(job: JobInfo): Int = refuse(job, "schedule")

    override fun enqueue(job: JobInfo, work: JobWorkItem): Int = refuse(job, "enqueue")

    override fun cancel(jobId: Int) = Unit

    override fun cancelAll() = Unit

    override fun cancelInAllNamespaces() = Unit

    override fun getAllPendingJobs(): List<JobInfo> = emptyList()

    override fun getPendingJob(jobId: Int): JobInfo? = null

    override fun getPendingJobsInAllNamespaces(): Map<String, List<JobInfo>> = emptyMap()

    override fun getPendingJobReason(jobId: Int): Int = PENDING_JOB_REASON_INVALID_JOB_ID

    override fun getPendingJobReasons(jobId: Int): IntArray = intArrayOf(PENDING_JOB_REASON_INVALID_JOB_ID)

    override fun canRunUserInitiatedJobs(): Boolean = false

    override fun forNamespace(namespace: String): JobScheduler = GuestJobScheduler(guestPackage, namespace)

    override fun getNamespace(): String? = jobNamespace

    private fun refuse(job: JobInfo, call: String): Int {
        val service = job.service.className
        if (logged.add(service)) {
            ArmbatLog.i(
                TAG,
                "JobScheduler.$call refused for $guestPackage: $service is not installed on this device " +
                    "(job ${job.id}${jobNamespace?.let { " in $it" } ?: ""}); further jobs for it are refused silently",
            )
        }
        return RESULT_FAILURE
    }

    private companion object {
        const val TAG = "Armbat"
        val logged: MutableSet<String> = ConcurrentHashMap.newKeySet()
    }
}
