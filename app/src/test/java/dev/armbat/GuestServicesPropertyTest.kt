// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Binder
import android.os.IBinder
import android.os.Looper
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.util.concurrent.Executor
import kotlin.random.Random

/**
 * The archive's services against a small copy of Android's service server
 * ([Phone]): the same calls give the same callbacks in the same order.
 *
 * The phone's rules, from ActiveServices: start ids count when startService is
 * called; onBind runs once for each different intent; onUnbind when the last
 * client of an intent leaves, onRebind only if it answered true; a stop with an
 * id that is not the newest is ignored; only a start or a BIND_AUTO_CREATE
 * client keeps a service; whatever was sent before the end still arrives first.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestServicesPropertyTest {
    private sealed interface Call {
        data class Start(val service: Int) : Call
        data class Stop(val service: Int) : Call
        data class Bind(val client: Int, val service: Int, val action: Int, val create: Boolean = true) : Call
        data class Unbind(val client: Int) : Call
        /** From the running service itself; [back] counts from the last start id it was given, null is stopSelf(). */
        data class StopSelf(val service: Int, val back: Int?) : Call
    }

    /** What the services do in their own callbacks, the same for the phone and for us. */
    private class Script(private val seed: Int, val stopsItself: Boolean, val unbindAnswers: (Random) -> Boolean) {
        private fun random(key: String) = Random(seed * 31 + key.hashCode())

        fun inside(service: Int, serial: Int, key: String): List<Call> {
            if (!stopsItself) return emptyList()
            val random = random("$service $serial $key")
            return List(if (random.nextInt(3) == 0) random.nextInt(1, 3) else 0) {
                if (serial < 3 && random.nextInt(4) == 0) Call.Start(service)
                else Call.StopSelf(service, if (random.nextBoolean()) null else random.nextInt(2))
            }
        }

        fun rebinds(service: Int, action: Int) = unbindAnswers(random("$service unbind $action"))

        fun noBinder(service: Int, action: Int) = random("$service bind $action").nextInt(6) == 0
    }

    /** A side of the comparison: what services and clients see. */
    private abstract class Side(val script: Script) {
        val log = ArrayList<String>()
        val clients = HashMap<Int, ArrayList<String>>()
        var idle = 0
        fun client(number: Int) = clients.getOrPut(number) { ArrayList() }
    }

    private class Phone(script: Script) : Side(script) {
        inner class Bound(val action: Int) {
            val clients = ArrayList<Client>()
            var asked = false
            var received = false
            var hasBound = false
            var rebind = false
        }

        class Client(val number: Int, val create: Boolean) { var gone = false }

        inner class Record(val service: Int) {
            var serial = 0
            var running = false
            var started = false
            var lastId = 0
            var seen = 0
            val bound = ArrayList<Bound>()
        }

        val records = HashMap<Int, Record>()
        val alive = HashSet<Record>()
        private val made = HashMap<Int, Int>()
        private val messages = ArrayDeque<() -> Unit>()
        val owner = HashMap<Int, Record>()

        fun settle() { while (messages.isNotEmpty()) messages.removeFirst()() }

        private fun run(record: Record, key: String, what: String, body: () -> Unit = {}) = messages.addLast {
            log += "${record.service}#${record.serial} $what"
            if (what.startsWith("start ")) record.seen = what.removePrefix("start ").toInt()
            for (call in script.inside(record.service, record.serial, key)) log += "$call = ${answer(call, record)}"
            body()
        }

        private fun bringUp(record: Record) {
            if (record.running) return
            record.running = true
            record.serial = made.merge(record.service, 1, Int::plus)!!
            alive += record
            run(record, "create", "create")
            for (bound in record.bound) if (bound.clients.isNotEmpty()) askBind(record, bound, false)
        }

        private fun askBind(record: Record, bound: Bound, again: Boolean) {
            if (bound.asked && !again) return
            bound.asked = true
            bound.hasBound = true
            bound.rebind = false
            if (again) {
                run(record, "rebind", "rebind ${bound.action}")
            } else {
                run(record, "bind", "bind ${bound.action}") {
                    bound.received = true
                    for (client in bound.clients.toList()) connect(record, bound, client)
                }
            }
        }

        private fun connect(record: Record, bound: Bound, client: Client) = messages.addLast {
            if (client in bound.clients) {
                client(client.number) += if (script.noBinder(record.service, bound.action)) "null ${record.service}"
                else "connected ${record.service}#${record.serial} ${bound.action}"
            }
        }

        private fun endIfNotNeeded(record: Record) {
            if (record.started || record.bound.any { b -> b.clients.any { it.create } }) return
            records.remove(record.service)
            for (bound in record.bound) {
                for (client in bound.clients) {
                    client.gone = true
                    messages.addLast { client(client.number) += listOf("disconnected", "died") }
                }
            }
            if (!record.running) return
            for (bound in record.bound) if (bound.hasBound) {
                bound.hasBound = false
                run(record, "unbind", "unbind ${bound.action}")
            }
            run(record, "destroy", "destroy") {
                alive -= record
                if (alive.isEmpty()) idle++
            }
        }

        fun answer(call: Call, self: Record? = null): Any? = when (call) {
            is Call.Start -> {
                val record = records.getOrPut(call.service) { Record(call.service) }
                bringUp(record)
                record.started = true
                val id = ++record.lastId
                run(record, "start$id", "start $id")
                true
            }
            is Call.Stop -> {
                records[call.service]?.let {
                    it.started = false
                    endIfNotNeeded(it)
                }
                Unit
            }
            is Call.Bind -> {
                val record = records.getOrPut(call.service) { Record(call.service) }
                val client = Client(call.client, call.create)
                val bound = record.bound.firstOrNull { it.action == call.action } ?: Bound(call.action).also { record.bound += it }
                bound.clients += client
                owner[call.client] = record
                if (call.create) bringUp(record)
                if (bound.received) {
                    connect(record, bound, client)
                    if (bound.clients.size == 1 && bound.rebind) askBind(record, bound, true)
                } else if (record.running) {
                    askBind(record, bound, false)
                }
                true
            }
            is Call.Unbind -> {
                val record = owner.remove(call.client)
                if (record == null) false else {
                    for (bound in record.bound) {
                        val mine = bound.clients.filter { it.number == call.client && !it.gone }
                        if (mine.isEmpty()) continue
                        bound.clients -= mine.toSet()
                        if (bound.clients.isEmpty() && bound.hasBound) {
                            bound.hasBound = false
                            run(record, "unbind", "unbind ${bound.action}") {
                                if (script.rebinds(record.service, bound.action)) {
                                    if (bound.clients.isNotEmpty() && records[record.service] === record) askBind(record, bound, true)
                                    else bound.rebind = true
                                }
                            }
                        }
                        // Clients without BIND_AUTO_CREATE never kept it, so their leaving does not end it.
                        if (mine.any { it.create }) endIfNotNeeded(record)
                    }
                    true
                }
            }
            is Call.StopSelf -> {
                val record = self ?: records[call.service]
                if (record == null || records[record.service] !== record || !record.running) false
                else if (stopId(call, record.seen).let { it >= 0 && it != record.lastId }) false
                else {
                    record.started = false
                    endIfNotNeeded(record)
                    true
                }
            }
        }
    }

    private class Ours(script: Script) : Side(script) {
        private var manager: Any? = null
        private val made = HashMap<Int, Int>()
        private val tokens = HashMap<Int, Probe>()
        private val connections = HashMap<Int, ServiceConnection>()
        private var onExecutor = false

        inner class Probe(val service: Int, val token: IBinder) : Service() {
            val serial = made.merge(service, 1, Int::plus)!!
            var lastId = 0
            private val binders = HashMap<Int, IBinder>()

            private fun step(key: String, what: String) {
                log += "$service#$serial $what"
                for (call in script.inside(service, serial, key)) log += "$call = ${answer(call, this)}"
            }

            override fun onCreate() = step("create", "create")
            override fun onDestroy() = step("destroy", "destroy")
            override fun onStartCommand(intent: Intent, flags: Int, startId: Int): Int {
                lastId = startId
                step("start$startId", "start $startId")
                return START_NOT_STICKY
            }

            override fun onBind(intent: Intent): IBinder? {
                val action = intent.action!!.toInt()
                step("bind", "bind $action")
                if (script.noBinder(service, action)) return null
                return object : Binder() { override fun getInterfaceDescriptor() = "$service#$serial $action" }
                    .also { check(binders.put(action, it) == null) }
            }

            override fun onUnbind(intent: Intent): Boolean {
                val action = intent.action!!.toInt()
                step("unbind", "unbind $action")
                return script.rebinds(service, action)
            }

            override fun onRebind(intent: Intent) = step("rebind", "rebind ${intent.action}")
        }

        val services = GuestServices(
            resolve = { intent -> intent.component?.takeIf { it.packageName == GUEST } },
            create = { component, token, activityManager ->
                manager = activityManager
                Probe(component.className.removePrefix("S").toInt(), token).also { tokens[it.service] = it }
            },
            idle = { idle++ },
            foreground = GuestForeground { null },
        )

        private fun intent(service: Int) = Intent().setComponent(ComponentName(GUEST, "S$service"))

        /** Service.stopSelf and stopSelfResult are this one call. */
        fun stopSelf(service: Int, id: Int): Boolean = stopToken(tokens.getValue(service), id)

        private fun stopToken(probe: Probe, id: Int): Boolean {
            val type = Class.forName("android.app.IActivityManager")
            return type.getMethod("stopServiceToken", ComponentName::class.java, IBinder::class.java, Int::class.javaPrimitiveType)
                .invoke(manager, ComponentName(GUEST, "S${probe.service}"), probe.token, id) as Boolean
        }

        fun answer(call: Call, self: Probe? = null): Any? = when (call) {
            is Call.Start -> services.start(intent(call.service)) != null
            is Call.Stop -> {
                services.stop(intent(call.service))
                Unit
            }
            is Call.Bind -> {
                val connection = connections.getOrPut(call.client) { connection(call.client) }
                val flags = (if (call.create) Context.BIND_AUTO_CREATE else 0) or Context.BIND_IMPORTANT
                val executor = Executor {
                    onExecutor = true
                    it.run()
                    onExecutor = false
                }
                services.bind(intent(call.service).setAction("${call.action}"), connection, flags, executor.takeIf { call.client % 3 == 0 })
            }
            is Call.Unbind -> services.unbind(connections.getOrPut(call.client) { connection(call.client) })
            is Call.StopSelf -> {
                val probe = self ?: tokens[call.service]
                if (probe == null) false else stopToken(probe, stopId(call, probe.lastId))
            }
        }

        private fun seen(number: Int, what: String) {
            assertEquals("client $number is called where it asked to be", number % 3 == 0, onExecutor)
            client(number) += what
        }

        private fun connection(number: Int) = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName, service: IBinder) {
                seen(number, "connected ${service.interfaceDescriptor}")
            }

            override fun onServiceDisconnected(name: ComponentName) {
                seen(number, "disconnected")
            }

            override fun onBindingDied(name: ComponentName) {
                seen(number, "died")
            }

            override fun onNullBinding(name: ComponentName) {
                seen(number, "null ${name.className.removePrefix("S")}")
            }
        }
    }

    private var ends = 0

    private fun compare(random: Random, script: Script, burst: Int, next: (Phone, Int) -> Call) {
        val phone = Phone(script)
        val ours = Ours(script)
        val calls = ArrayList<Any>()
        repeat(random.nextInt(3, 14)) { turn ->
            repeat(random.nextInt(1, burst + 1)) {
                val call = next(phone, turn * 100 + it)
                calls += call
                assertEquals("answer of the last of $calls", phone.answer(call), ours.answer(call))
            }
            calls += "|"
            phone.settle()
            shadowOf(Looper.getMainLooper()).idle()
            if (burst == 1) {
                assertEquals("callbacks of $calls", phone.log.joinToString("\n"), ours.log.joinToString("\n"))
            } else {
                // A phone has no order between two services, and may leave out an onRebind and the onUnbind after it when both
                // are asked for before onUnbind has answered: what is left counts.
                fun left(log: List<String>) = log.filter { "unbind " in it || "rebind " in it }.groupBy { it.substringBefore(' ') + it.substringAfterLast(' ') }
                    .mapValues { (_, turns) -> turns.sumOf { if ("unbind " in it) 1L else -1L } }.filterValues { it != 0L }
                assertEquals("bound after $calls", left(phone.log), left(ours.log))
                for (service in 0..1) {
                    fun own(log: List<String>) = log.filter { it.startsWith("$service#") && "unbind " !in it && "rebind " !in it }.joinToString("\n")
                    assertEquals("callbacks of $calls", own(phone.log), own(ours.log))
                }
            }
            assertEquals("clients of $calls", phone.clients.filterValues { it.isNotEmpty() }, ours.clients.filterValues { it.isNotEmpty() })
            // The end of the last one is told to the process; within a burst a newer one may already be on its way.
            if (burst == 1) assertEquals("ends of the last service in $calls", phone.idle, ours.idle)
        }
        ends += phone.log.count { it.endsWith("destroy") }
    }

    private fun calls(random: Random, actions: Int = 2, create: () -> Boolean = { true }): (Phone, Int) -> Call = { phone, fresh ->
        when (random.nextInt(10)) {
            0, 1, 2 -> Call.Start(random.nextInt(2))
            3 -> Call.Stop(random.nextInt(2)).takeIf { phone.records[it.service]?.started == true } ?: Call.Start(random.nextInt(2))
            4, 5, 6 -> Call.Bind(fresh, random.nextInt(2), random.nextInt(actions), create())
            7, 8 -> Call.Unbind(phone.owner.keys.sorted().randomOrNull(random) ?: 9999)
            else -> Call.StopSelf(random.nextInt(2), if (random.nextBoolean()) null else random.nextInt(2))
                .takeIf { phone.records[it.service]?.running == true && phone.records[it.service]!!.seen > 0 } ?: Call.Start(random.nextInt(2))
        }
    }

    @Test
    fun oneCallAtATime() {
        forAll(700) { random ->
            compare(random, Script(random.nextInt(), stopsItself = false) { true }, burst = 1, next = calls(random))
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("services that ended: $ends", ends > 300)
    }

    /** stopSelf() and stopSelf(id) from the service's own callbacks, once or twice, with newer starts on the way. */
    @Test
    fun aServiceThatStopsItselfEndsOnce() = forAll(700) { random ->
        val script = Script(random.nextInt(), stopsItself = true) { true }
        val phone = Phone(script)
        val ours = Ours(script)
        val calls = ArrayList<Call>()
        repeat(random.nextInt(2, 8)) {
            repeat(random.nextInt(1, 3)) {
                val call = if (random.nextInt(4) == 0) Call.Bind(calls.size, 0, 0) else Call.Start(random.nextInt(2))
                calls += call
                phone.answer(call)
                ours.answer(call)
            }
            phone.settle()
            shadowOf(Looper.getMainLooper()).idle()
            fun plain(log: List<String>) = log.filter { "StopSelf" !in it }.joinToString("\n")
            assertEquals("callbacks of $calls", plain(phone.log), plain(ours.log))
        }
    }

    /** stopSelfResult(id) says at once whether the service ends: not while a newer start is on its way. */
    @Test
    fun anOldStartIdNeverEndsAService() = forAll(300) { random ->
        val ours = Ours(Script(random.nextInt(), stopsItself = false) { true })
        ours.answer(Call.Start(0))
        shadowOf(Looper.getMainLooper()).idle()
        var newest = 1
        repeat(random.nextInt(1, 6)) {
            repeat(random.nextInt(3)) {
                ours.answer(Call.Start(0))
                newest++
            }
            if (random.nextBoolean()) shadowOf(Looper.getMainLooper()).idle()
            if (newest > 1) {
                assertEquals("stopSelfResult(${newest - 1}) with start $newest sent", false, ours.stopSelf(0, newest - 1))
            }
        }
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals((1..newest).map { "0#1 start $it" }, ours.log.drop(1))
    }

    /** onUnbind that answers false means no onRebind, and no onUnbind for a client that comes later. */
    @Test
    fun onUnbindFollowsOnBindOrOnRebindOnly() = forAll(700) { random ->
        compare(random, Script(random.nextInt(), stopsItself = false) { it.nextBoolean() }, burst = 1, next = calls(random))
    }

    /** Calls that come faster than the main thread runs them: a client gone before its service came leaves nothing running. */
    @Test
    fun callsInOneMessageLeaveNothingBehind() = forAll(700) { random ->
        val next = calls(random)
        compare(random, Script(random.nextInt(), stopsItself = false) { true }, burst = 3) { phone, fresh ->
            next(phone, fresh).let { if (it is Call.StopSelf) Call.Start(it.service) else it }
        }
    }

    /** One connection bound twice is one client: a single unbindService lets go of both. */
    @Test
    fun oneConnectionBoundTwiceIsOneClient() = forAll(300) { random ->
        val script = Script(1, stopsItself = false) { true }
        val ours = Ours(script)
        val times = random.nextInt(2, 4)
        val binds = List(times) { Call.Bind(1, random.nextInt(2), random.nextInt(2)) }
        for (bind in binds) {
            ours.answer(bind)
            shadowOf(Looper.getMainLooper()).idle()
        }
        assertEquals(true, ours.answer(Call.Unbind(1)))
        shadowOf(Looper.getMainLooper()).idle()
        for (service in binds.map { it.service }.distinct()) {
            assertEquals("$binds: ${ours.log}", "$service#1 destroy", ours.log.last { it.startsWith("$service#1") })
        }
        assertEquals("$binds: ${ours.log}", 1, ours.idle)
    }

    /** A client without BIND_AUTO_CREATE waits for the service and does not keep it. One intent: a phone binds waiting intents in no fixed order. */
    @Test
    fun aClientThatDoesNotCreateDoesNotKeep() = forAll(700) { random ->
        compare(random, Script(random.nextInt(), stopsItself = false) { true }, burst = 1, next = calls(random, actions = 1) { random.nextInt(3) == 0 })
    }

    private companion object {
        fun stopId(call: Call.StopSelf, seen: Int) = if (call.back == null || seen == 0) -1 else maxOf(seen - call.back, 1)

        const val GUEST = "com.example.game"
    }
}
