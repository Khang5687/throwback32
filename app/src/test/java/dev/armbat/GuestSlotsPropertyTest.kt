// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.ServiceInfo
import android.os.Binder
import android.os.IBinder
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.util.concurrent.Executor
import kotlin.random.Random

/** The archive's other processes live in our eight slot processes: one each, and never two in one. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestSlotsPropertyTest {
    private val app = RuntimeEnvironment.getApplication()

    @After
    fun reset() {
        GuestProviders.connector = null
    }

    /** The platform's side: which slot services run, for whom, and what they were told. */
    private class Platform(base: Context) : ContextWrapper(base) {
        class SlotState(var process: String?) {
            var started = false
            val connections = ArrayList<ServiceConnection>()
        }

        val slots = HashMap<String, SlotState>()
        val names = HashMap<ServiceConnection, String>()
        val identities = ArrayList<Pair<Intent, Intent>>()
        var refuse = false

        override fun getApplicationContext(): Context = this

        @Suppress("DEPRECATION")
        private fun reach(intent: Intent): SlotState {
            val name = intent.component!!.className
            val process = intent.getStringExtra(GuestSlotService.EXTRA_PROCESS)
            val slot = slots.getOrPut(name) { SlotState(process) }
            if (!slot.started && slot.connections.isEmpty()) slot.process = process
            assertEquals("$name still runs ${slot.process}", slot.process, process)
            val inner = intent.getParcelableExtra<Intent>(GuestSlotService.EXTRA_INTENT)!!
            for ((outer, guest) in identities) {
                if (outer.component == intent.component) {
                    assertEquals("$guest and $inner", guest.filterEquals(inner), outer.filterEquals(intent))
                }
            }
            identities += intent to inner
            return slot
        }

        override fun startService(service: Intent): ComponentName? {
            reach(service).started = true
            return service.component
        }

        override fun stopService(name: Intent): Boolean {
            val slot = slots[name.component!!.className] ?: return false
            return slot.started.also { slot.started = false }
        }

        override fun bindService(service: Intent, conn: ServiceConnection, flags: Int): Boolean {
            if (refuse) return false
            reach(service).connections += conn
            conn.onServiceConnected(service.component!!, Binder())
            return true
        }

        override fun bindService(service: Intent, flags: Int, executor: Executor, conn: ServiceConnection): Boolean =
            bindService(service, conn, flags)

        override fun unbindService(conn: ServiceConnection) {
            assertTrue("unbound without a bind", slots.values.count { it.connections.removeAll { c -> c === conn } } > 0)
        }
    }

    private class Client : ServiceConnection {
        val connected = ArrayList<String>()
        override fun onServiceConnected(name: ComponentName, service: IBinder) { connected += name.className }
        override fun onServiceDisconnected(name: ComponentName) = Unit
    }

    /** S<process>_<n> is service n of process "<guest>:p<process>"; "Main" runs with the activities. */
    private fun slots(platform: Context, processes: Int): GuestSlots {
        val path = "/games/slots.apk"
        shadowOf(app.packageManager).setPackageArchiveInfo(path, PackageInfo().apply {
            packageName = GUEST
            applicationInfo = ApplicationInfo().apply {
                packageName = GUEST
                processName = GUEST
            }
            services = Array(processes * 2 + 1) { index ->
                ServiceInfo().apply {
                    packageName = GUEST
                    name = if (index == processes * 2) "Main" else "S${index / 2}_${index % 2}"
                    processName = if (index == processes * 2) GUEST else "$GUEST:p${index / 2}"
                }
            }
        })
        return GuestSlots(platform, path, GUEST, GuestServiceProcesses.read(app, path), ownProcess = null)
    }

    private fun intent(random: Random, process: Int, service: Int) =
        Intent(listOf(null, "a", "b").random(random)).setComponent(ComponentName(GUEST, "S${process}_$service"))

    /** [services] is how many services of one process are used, [again] whether a connection is used for more than one bind. */
    private fun play(random: Random, services: Int, again: Boolean) {
        val platform = Platform(app)
        val slots = slots(platform, PROCESSES)
        val started = HashSet<Pair<Int, Int>>()
        // Each client and the processes it is bound to.
        val bound = LinkedHashMap<Client, ArrayList<Pair<Int, Int>>>()
        val log = ArrayList<String>()
        fun busy() = started.map { it.first }.toSet() + bound.values.flatten().map { it.first }
        repeat(random.nextInt(5, 40)) {
            val process = random.nextInt(PROCESSES)
            val service = random.nextInt(services)
            val room = process in busy() || busy().size < GuestSlotService.SLOTS
            when (random.nextInt(7)) {
                0, 1 -> {
                    log += "start $process $service"
                    val component = slots.start(intent(random, process, service))
                    assertEquals("$log", if (room) ComponentName(GUEST, "S${process}_$service") else null, component)
                    if (room) started += process to service
                }
                2 -> {
                    log += "stop $process $service"
                    assertEquals("$log", process to service in started, slots.stop(intent(random, process, service)))
                    started -= process to service
                }
                3, 4 -> {
                    val client = if (again && random.nextBoolean()) bound.keys.randomOrNull(random) ?: Client() else Client()
                    platform.refuse = random.nextInt(6) == 0
                    log += "bind $process $service, refused ${platform.refuse}, used ${client in bound}"
                    val before = client.connected.size
                    val answer = slots.bind(intent(random, process, service), client, Context.BIND_AUTO_CREATE, null, null)
                    assertEquals("$log", room && !platform.refuse, answer)
                    if (answer == true) {
                        bound.getOrPut(client) { ArrayList() } += process to service
                        assertEquals("$log", listOf("S${process}_$service"), client.connected.drop(before))
                    }
                }
                5 -> bound.keys.randomOrNull(random)?.let { client ->
                    log += "unbind ${bound[client]}"
                    assertTrue("$log", slots.unbind(client))
                    assertTrue("twice", !slots.unbind(client))
                    bound -= client
                }
                else -> {
                    // The main process's own service is not a slot's.
                    val own = Intent().setComponent(ComponentName(GUEST, "Main"))
                    assertNull(slots.start(own))
                    assertNull(slots.stop(own))
                    assertNull(slots.bind(own, Client(), Context.BIND_AUTO_CREATE, null, null))
                }
            }
            val running = platform.slots.values.filter { it.started || it.connections.isNotEmpty() }
            assertEquals("one slot for each process after $log", busy().map { "$GUEST:p$it" }.sorted(), running.map { it.process!! }.sorted())
            for (slot in running) {
                val number = slot.process!!.substringAfter(":p").toInt()
                assertEquals("p$number is started after $log", started.any { it.first == number }, slot.started)
            }
        }
    }

    @Test
    fun aSlotHoldsOneProcessUntilNobodyNeedsIt() = forAll(700) { random -> play(random, services = 1, again = false) }

    /** Two services of one process: the end of the first leaves the second running. */
    @Test
    fun theLastServiceOfAProcessEndsIt() = forAll(500) { random -> play(random, services = 2, again = false) }

    /** One connection may be bound to services in several processes; it hears of each by its own name. */
    @Test
    fun oneConnectionReachesEveryServiceItIsBoundTo() = forAll(500) { random -> play(random, services = 1, again = true) }

    private companion object {
        const val GUEST = "com.example.game"
        const val PROCESSES = 10
    }
}
