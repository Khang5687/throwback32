// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.job.JobInfo
import android.app.job.JobScheduler
import android.app.job.JobWorkItem
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.PersistableBundle
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implements
import kotlin.random.Random

/** Robolectric's own shadow is abstract and can not stand behind a scheduler written here. */
@Implements(JobScheduler::class)
class PlainJobScheduler

/** Jobs of several archives over the phone's one scheduler: each reads back what it scheduled, and nobody touches another's. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], shadows = [PlainJobScheduler::class])
class GuestJobsPropertyTest {
    private val app = RuntimeEnvironment.getApplication()

    /** The phone's scheduler for the container's uid: one map per namespace, a job with the same id replaced. */
    private class Phone(private val name: String?, private val all: HashMap<String?, HashMap<Int, JobInfo>>) : JobScheduler() {
        private val jobs get() = all.getOrPut(name) { HashMap() }
        override fun schedule(job: JobInfo): Int {
            assertEquals("the phone knows only the container's service", BuildConfig.APPLICATION_ID, job.service.packageName)
            jobs[job.id] = job
            return RESULT_SUCCESS
        }
        override fun enqueue(job: JobInfo, work: JobWorkItem) = schedule(job)
        override fun cancel(jobId: Int) { jobs.remove(jobId) }
        override fun cancelAll() = jobs.clear()
        override fun getAllPendingJobs() = jobs.values.toList()
        override fun getPendingJob(jobId: Int) = jobs[jobId]
        override fun forNamespace(namespace: String): JobScheduler = Phone(namespace, all)
        override fun getNamespace() = name
        override fun getPendingJobsInAllNamespaces(): Map<String, List<JobInfo>> {
            @Suppress("UNCHECKED_CAST")
            return all.filterValues { it.isNotEmpty() }.mapValues { it.value.values.toList() } as Map<String, List<JobInfo>>
        }
    }

    @Before
    fun setUp() {
        shadowOf(app.packageManager).installPackage(PackageInfo().apply {
            packageName = HOST
            applicationInfo = ApplicationInfo().apply { packageName = HOST }
        })
    }

    private val managers = HashMap<String, GuestPackageManager>()

    private fun scheduler(phone: JobScheduler, guest: String): GuestJobScheduler {
        val manager = managers.getOrPut(guest) {
            val info = ApplicationInfo().apply { packageName = guest }
            shadowOf(app.packageManager).setPackageArchiveInfo("/games/$guest.apk", PackageInfo().apply {
                packageName = guest
                applicationInfo = info
                services = arrayOf("Work" to guest, "Far" to "$guest:far").map { (type, process) ->
                    ServiceInfo().apply {
                        packageName = guest
                        name = "$guest.$type"
                        processName = process
                    }
                }.toTypedArray()
            })
            GuestPackageManager(app.packageManager, info, "/games/$guest.apk", null, HOST, app.cacheDir)
        }
        val host = object : ContextWrapper(app) {
            override fun getSystemService(name: String): Any? = if (name == Context.JOB_SCHEDULER_SERVICE) phone else super.getSystemService(name)
        }
        return GuestJobScheduler(object : ContextWrapper(host) {
            override fun getPackageName() = guest
            override fun getPackageManager(): PackageManager = manager
        }, guest)
    }

    /** A job with a random set of constraints that JobInfo.Builder takes together. */
    private fun job(random: Random, guest: String, service: String = "Work"): JobInfo {
        val builder = JobInfo.Builder(random.nextInt(4), ComponentName(guest, "$guest.$service"))
        fun maybe(set: () -> Unit) { if (random.nextInt(3) == 0) set() }
        maybe { builder.setExtras(PersistableBundle().apply { putString("work", "w${random.nextInt(9)}") }) }
        maybe { builder.setRequiresCharging(true) }
        maybe { builder.setRequiresBatteryNotLow(true) }
        maybe { builder.setRequiresStorageNotLow(true) }
        maybe { builder.setRequiredNetworkType(listOf(JobInfo.NETWORK_TYPE_ANY, JobInfo.NETWORK_TYPE_UNMETERED).random(random)) }
        maybe { builder.setPriority(listOf(JobInfo.PRIORITY_MIN, JobInfo.PRIORITY_LOW, JobInfo.PRIORITY_DEFAULT).random(random)) }
        if (random.nextBoolean()) {
            maybe { builder.setRequiresDeviceIdle(true) }
        } else {
            maybe { builder.setBackoffCriteria(random.nextLong(10_000, 99_000), random.nextInt(2)) }
        }
        if (random.nextInt(4) == 0) {
            val every = random.nextLong(JobInfo.getMinPeriodMillis(), 9_000_000)
            builder.setPeriodic(every, random.nextLong(JobInfo.getMinFlexMillis(), every))
        } else {
            // Zero counts as set: it is how a job without constraints asks to run now.
            maybe { builder.setMinimumLatency(random.nextLong(3) * 1000) }
            maybe { builder.setOverrideDeadline(random.nextLong(3) * 5000) }
        }
        return builder.build()
    }

    @Test
    fun aJobReadsBackAsItWasScheduled() = forAll(1000) { random ->
        val phone = Phone(null, HashMap())
        val jobs = scheduler(phone, "com.game")
        val job = job(random, "com.game")
        val answer = if (random.nextBoolean()) jobs.schedule(job) else jobs.enqueue(job, JobWorkItem(Intent()))
        assertEquals(JobScheduler.RESULT_SUCCESS, answer)
        assertEquals(job, jobs.getPendingJob(job.id))
        assertEquals(listOf(job), jobs.allPendingJobs)
        assertEquals("nothing of ours in its extras", job.extras.keySet(), jobs.getPendingJob(job.id)!!.extras.keySet())
        // A service of another process, or of nobody, can not be promised a run.
        for (service in listOf("Far", "None")) assertEquals(JobScheduler.RESULT_FAILURE, jobs.schedule(job(random, "com.game", service)))
        assertEquals(1, jobs.allPendingJobs.size)
    }

    /** Several archives, each with namespaces of its own, against one map per archive and namespace. */
    private fun neighbours(random: Random, guests: List<String>) {
        val phone = Phone(null, HashMap())
        val model = HashMap<Pair<String, String?>, HashMap<Int, JobInfo>>()
        repeat(random.nextInt(2, 20)) {
            val guest = guests.random(random)
            val space = listOf(null, "two", "x").random(random)
            val root = scheduler(phone, guest)
            val jobs = if (space == null) root else root.forNamespace(space)
            val mine = model.getOrPut(guest to space) { HashMap() }
            when (random.nextInt(8)) {
                in 0..4 -> job(random, guest).let { job ->
                    jobs.schedule(job)
                    mine[job.id] = job
                }
                5 -> random.nextInt(4).let { id ->
                    jobs.cancel(id)
                    mine.remove(id)
                }
                6 -> {
                    jobs.cancelAll()
                    mine.clear()
                }
                else -> {
                    jobs.cancelInAllNamespaces()
                    model.filterKeys { it.first == guest }.values.forEach { it.clear() }
                }
            }
            for ((key, expected) in model) {
                val reader = scheduler(phone, key.first).let { if (key.second == null) it else it.forNamespace(key.second!!) }
                assertEquals("$key", expected, reader.allPendingJobs.associateBy { it.id })
            }
            for (name in guests) {
                val expected = model.filter { it.key.first == name && it.value.isNotEmpty() }.map { it.key.second to it.value.keys.toSet() }.toMap()
                val found: Map<out String?, List<JobInfo>> = scheduler(phone, name).pendingJobsInAllNamespaces
                assertEquals("$name, all namespaces", expected, found.filterValues { it.isNotEmpty() }.mapValues { (_, list) -> list.map { it.id }.toSet() })
            }
        }
    }

    @Test
    fun oneArchivesJobsAreItsOwn() = forAll(300) { random -> neighbours(random, listOf("com.game", "org.other")) }

    /** A package name may begin with another one. */
    @Test
    fun aLongerPackageNameIsAnotherArchive() = forAll(300) { random -> neighbours(random, listOf("com.game", "com.game.two", "com.gamer")) }

    /** Below API 34 there is one namespace for all of them. */
    @Test
    @Config(sdk = [33, 34])
    fun theContainersOwnJobIsNobodysToSeeOrCancel() {
        val phone = Phone(null, HashMap())
        val own = SelfUpdate.job(app)
        phone.schedule(own)
        val jobs = scheduler(phone, "com.game")
        jobs.schedule(job(Random(1), "com.game"))
        assertEquals(1, jobs.allPendingJobs.size)
        assertEquals(null, jobs.getPendingJob(own.id))
        jobs.cancelAll()
        jobs.cancelInAllNamespaces()
        assertEquals(emptyList<JobInfo>(), jobs.allPendingJobs)
        assertEquals(listOf(own), phone.allPendingJobs)
    }

    @Test
    fun theInputsSetZeroDeadlines() {
        if (System.getenv("TB32_PROP_SEEDS") != null) return
        var zero = 0
        forAll(1000) { random ->
            val job = job(random, "com.game")
            val late = JobInfo::class.java.getMethod("hasLateConstraint").invoke(job) as Boolean
            if (late && !job.isPeriodic && job.maxExecutionDelayMillis == 0L) zero++
        }
        assertTrue("jobs with a deadline of zero: $zero", zero > 30)
    }

    private companion object {
        const val HOST = "dev.armbat.host"
    }
}
