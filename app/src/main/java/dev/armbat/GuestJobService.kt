// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.app.Service
import android.app.job.JobParameters
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Binder
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Parcel
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * The platform's side of the archive's jobs (see GuestJobScheduler).
 *
 * The platform runs a job by binding its service and calling the job
 * interface the service's onBind returned. This service answers with a
 * binder that, for each call, finds the archive's job service the job was
 * scheduled for, binds it in this process as the archive's other services are
 * bound (GuestServices), and passes the platform's call on to the interface
 * that service's onBind returned, with the archive's own extras. The call
 * carries the platform's callback, so the archive's service acknowledges,
 * dequeues work and finishes the job with the platform directly, and the
 * platform's timeouts and stop requests reach it as on a device.
 *
 * A job that comes due while the guest's main process does not run here is
 * acknowledged as done at once (logged): the platform would have started the
 * installed app's process, which the container cannot do for an archive.
 */
class GuestJobService : Service() {

    private class Link(val application: Application) : ServiceConnection {
        val bound = CountDownLatch(1)

        @Volatile
        var binder: IBinder? = null

        override fun onServiceConnected(name: ComponentName, service: IBinder) {
            binder = service
            bound.countDown()
        }

        override fun onServiceDisconnected(name: ComponentName) {
            binder = null
        }

        override fun onNullBinding(name: ComponentName) {
            bound.countDown()
        }
    }

    private val links = ConcurrentHashMap<ComponentName, Link>()
    private val main = Handler(Looper.getMainLooper())

    private val jobs = object : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            if (code < FIRST_CALL_TRANSACTION || code > LAST_CALL_TRANSACTION) {
                return super.onTransact(code, data, reply, flags)
            }
            data.enforceInterface(DESCRIPTOR)
            if (data.readInt() == 0) {
                return true
            }
            val params = JobParameters.CREATOR.createFromParcel(data)
            forward(code, params, data, data.dataPosition(), flags)
            return true
        }
    }

    override fun onBind(intent: Intent?): IBinder = jobs

    override fun onDestroy() {
        unbindAll()
        super.onDestroy()
    }

    private fun forward(code: Int, params: JobParameters, data: Parcel, rest: Int, flags: Int) {
        val extras = params.extras
        val guestPackage = extras.getString(GuestJobScheduler.EXTRA_PACKAGE)
        val service = extras.getString(GuestJobScheduler.EXTRA_SERVICE)
        val application = GuestJobScheduler.running
        if (guestPackage == null || service == null) {
            return abandon(code, params, "job ${params.jobId} names no guest service")
        }
        if (application == null || application.packageName != guestPackage) {
            return abandon(code, params, "job ${params.jobId} for $guestPackage came due while it is not running")
        }
        val component = ComponentName(guestPackage, service)
        val target = target(application, component)
            ?: return abandon(code, params, "job ${params.jobId}: ${component.flattenToShortString()} did not bind")
        extras.remove(GuestJobScheduler.EXTRA_PACKAGE)
        extras.remove(GuestJobScheduler.EXTRA_SERVICE)
        val forwarded = Parcel.obtain()
        try {
            forwarded.writeInterfaceToken(DESCRIPTOR)
            forwarded.writeInt(1)
            params.writeToParcel(forwarded, 0)
            forwarded.appendFrom(data, rest, data.dataSize() - rest)
            target.transact(code, forwarded, null, flags or IBinder.FLAG_ONEWAY)
        } catch (error: Exception) {
            ArmbatLog.w(TAG, "jobs: ${component.flattenToShortString()} job ${params.jobId} not delivered", error)
        } finally {
            forwarded.recycle()
        }
        if (code == START_JOB && reported.add(component.className)) {
            ArmbatLog.i(TAG, "jobs: ${component.flattenToShortString()} runs job ${params.jobId}")
        }
    }

    /** The job interface of the archive's [component], bound in this process on first use. */
    private fun target(application: Application, component: ComponentName): IBinder? {
        var link = links[component]
        if (link != null && link.application !== application) {
            // The guest started again in this process: its services are new.
            unbindAll()
            link = null
        }
        if (link == null) {
            val fresh = Link(application)
            link = links.putIfAbsent(component, fresh) ?: fresh
            if (link === fresh) {
                main.post {
                    val bound = runCatching {
                        application.bindService(Intent().setComponent(component), fresh, Context.BIND_AUTO_CREATE)
                    }.getOrDefault(false)
                    if (!bound) {
                        links.remove(component, fresh)
                        fresh.bound.countDown()
                    }
                }
            }
        }
        link.bound.await(BIND_WAIT_SECONDS, TimeUnit.SECONDS)
        return link.binder
    }

    private fun unbindAll() {
        val current = links.values.toList()
        links.clear()
        main.post { current.forEach { runCatching { it.application.unbindService(it) } } }
    }

    /**
     * Tells the platform a job it asked to start or stop is over, as an
     * installed app whose service returns false would: without it, the
     * platform holds the job until its timeout.
     */
    private fun abandon(code: Int, params: JobParameters, why: String) {
        if (reported.add("abandon:$why")) {
            ArmbatLog.w(TAG, "jobs: $why; ended unfinished")
        }
        runCatching {
            val callback = JobParameters::class.java.getMethod("getCallback").invoke(params)
            val type = Class.forName("android.app.job.IJobCallback")
            val ack = when (code) {
                START_JOB -> "acknowledgeStartMessage"
                STOP_JOB -> "acknowledgeStopMessage"
                else -> return
            }
            type.getMethod(ack, Int::class.javaPrimitiveType, Boolean::class.javaPrimitiveType)
                .invoke(callback, params.jobId, false)
        }.onFailure { ArmbatLog.w(TAG, "jobs: job ${params.jobId} not acknowledged", it) }
    }

    private companion object {
        const val TAG = "Armbat"
        const val DESCRIPTOR = "android.app.job.IJobService"
        const val BIND_WAIT_SECONDS = 10L

        val START_JOB = transaction("startJob")
        val STOP_JOB = transaction("stopJob")

        val reported: MutableSet<String> = ConcurrentHashMap.newKeySet()

        // Hidden from the container's target SDK on Android 12 to 16; with
        // -1 for both, abandon() told the platform nothing.
        fun transaction(name: String): Int = runCatching {
            GuestReflection.getDeclaredField(Class.forName("$DESCRIPTOR\$Stub"), "TRANSACTION_$name")
                .apply { isAccessible = true }
                .getInt(null)
        }.onFailure { ArmbatLog.w(TAG, "jobs: no transaction code for $name: $it") }.getOrDefault(-1)
    }
}
