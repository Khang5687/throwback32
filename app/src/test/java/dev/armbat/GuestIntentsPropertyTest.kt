// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ActivityInfo
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Looper
import android.os.Parcel
import android.os.PatternMatcher
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlin.random.Random

private val received = ArrayList<Pair<String, Intent>>()

/** The services the archive was asked to start, true for those that promise a notification. */
private val started = ArrayList<Pair<Boolean, Intent>>()

/** The archive's receivers: they write down what they get. */
internal open class NotingReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        received += javaClass.name to intent
    }
}

internal class ReceiverA : NotingReceiver()
internal class ReceiverB : NotingReceiver()
internal class ReceiverC : NotingReceiver()

/**
 * Broadcasts and PendingIntents of the archive: they reach the receivers a
 * phone's manifest rules name, once, with what the sender put in.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestIntentsPropertyTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val app = RuntimeEnvironment.getApplication()

    @Before
    fun setUp() {
        received.clear()
        GuestPendingIntents.host = app
        shadowOf(app.packageManager).installPackage(PackageInfo().apply {
            packageName = HOST
            applicationInfo = ApplicationInfo().apply { packageName = HOST }
        })
    }

    @After
    fun reset() {
        World(Random(1), emptyList(), 30)
        GuestReceivers::class.java.getDeclaredField("application").apply { isAccessible = true }.set(null, null)
        GuestPendingIntents.host = null
    }

    private class Data(val scheme: String?, val host: String?, val path: Pair<String, String>?, val type: String?)

    private class Filter(val actions: List<String>, val categories: List<String>, val data: Data?, val priority: Int = 0) {
        fun platform() = IntentFilter().also { filter ->
            actions.forEach(filter::addAction)
            categories.forEach(filter::addCategory)
            data?.scheme?.let(filter::addDataScheme)
            data?.type?.let(filter::addDataType)
            data?.host?.let { filter.addDataAuthority(it, null) }
            data?.path?.let { (kind, path) ->
                filter.addDataPath(path, if (kind == "path") PatternMatcher.PATTERN_LITERAL else PatternMatcher.PATTERN_PREFIX)
            }
        }

        fun node(): Node {
            val inside = actions.map { element("action", mapOf("name" to it)) } +
                categories.map { element("category", mapOf("name" to it)) } +
                listOfNotNull(data?.let {
                    val attributes = mapOf("scheme" to it.scheme, "host" to it.host, "mimeType" to it.type, it.path?.first.orEmpty() to it.path?.second)
                    element("data", attributes.filter { (name, value) -> name.isNotEmpty() && value != null }.mapValues { (_, value) -> value!! })
                })
            return element("intent-filter", mapOf("priority" to priority), *inside.toTypedArray())
        }
    }

    private class Receiver(val type: Class<*>, val enabled: Boolean, val filters: List<Filter>)

    private fun filter(random: Random, actions: List<String>) = Filter(
        actions.shuffled(random).take(random.nextInt(1, 3)),
        listOf("c1", "c2").filter { random.nextInt(4) == 0 },
        when (random.nextInt(4)) {
            0 -> Data("http", if (random.nextBoolean()) "a.com" else null, null, null)
            1 -> Data("http", "a.com", listOf("path", "pathPrefix").random(random) to "/x", null)
            2 -> Data(null, null, null, "text/plain")
            else -> null
        },
    )

    /** The archive in this process: its Application over a guest package manager that reads a real, compiled manifest. */
    private inner class World(random: Random, val receivers: List<Receiver>, target: Int) {
        private val file = File(folder.root, "game${apks++}.apk")
        val manager: GuestPackageManager
        val application = object : Application() {
            override fun startService(service: Intent): ComponentName? = service.component.also { started += false to service }
            override fun startForegroundService(service: Intent): ComponentName? = service.component.also { started += true to service }
        }

        init {
            val nodes = receivers.map { receiver ->
                // A name may be written short.
                val name = receiver.type.name.let { if (random.nextBoolean()) it.removePrefix(GUEST) else it }
                element("receiver", mapOf("name" to name), *receiver.filters.map { it.node() }.toTypedArray())
            }
            ZipOutputStream(file.outputStream()).use { zip ->
                zip.putNextEntry(ZipEntry("AndroidManifest.xml"))
                zip.write(androidManifest(element("application", *nodes.toTypedArray())))
            }
            val info = ApplicationInfo().apply {
                packageName = GUEST
                targetSdkVersion = target
            }
            shadowOf(app.packageManager).setPackageArchiveInfo(file.path, PackageInfo().also { archive ->
                archive.packageName = GUEST
                archive.applicationInfo = info
                archive.receivers = receivers.map { receiver ->
                    ActivityInfo().apply {
                        packageName = GUEST
                        name = receiver.type.name
                        enabled = receiver.enabled
                    }
                }.toTypedArray()
            })
            manager = GuestPackageManager(app.packageManager, info, file.path, null, HOST, File(folder.root, "components$apks"))
            val context = object : ContextWrapper(app) {
                override fun getPackageName() = GUEST
                override fun getPackageManager(): PackageManager = manager
                override fun getApplicationInfo() = info
                override fun getApplicationContext(): Context = application
            }
            GuestLauncher.attachBaseContext(application, context)
            GuestReceivers.install(application, javaClass.classLoader!!, GUEST, context)
        }

        fun matching(intent: Intent) = receivers.filter { receiver ->
            receiver.filters.any { it.platform().match(intent.action, intent.type, intent.scheme, intent.data, intent.categories, "") >= 0 }
        }

        fun enabled(receiver: Receiver): Boolean = when (manager.getComponentEnabledSetting(ComponentName(GUEST, receiver.type.name))) {
            PackageManager.COMPONENT_ENABLED_STATE_DEFAULT -> receiver.enabled
            else -> manager.getComponentEnabledSetting(ComponentName(GUEST, receiver.type.name)) == PackageManager.COMPONENT_ENABLED_STATE_ENABLED
        }

        fun toggle(random: Random) {
            if (receivers.isEmpty() || random.nextInt(3) > 0) return
            manager.setComponentEnabledSetting(ComponentName(GUEST, receivers.random(random).type.name), random.nextInt(3), 0)
        }
    }

    private fun receivers(random: Random, actions: List<String>, filters: Int) =
        listOf(ReceiverA::class.java, ReceiverB::class.java, ReceiverC::class.java).take(random.nextInt(1, 4)).map { type ->
            Receiver(type, random.nextInt(5) > 0, List(random.nextInt(filters + 1)) { filter(random, actions) })
        }

    private fun intent(random: Random, actions: List<String>) = Intent(actions.random(random)).apply {
        when (random.nextInt(4)) {
            0 -> data = Uri.parse(listOf("http://a.com/x", "http://a.com/x/y", "http://b.com/", "ftp://a.com/x").random(random))
            1 -> type = listOf("text/plain", "image/png").random(random)
        }
        if (random.nextInt(4) == 0) addCategory(listOf("c1", "c2").random(random))
        putExtra("n", random.nextInt(100))
    }

    private fun drain(): List<Pair<String, Int>> {
        shadowOf(Looper.getMainLooper()).idle()
        val got = received.map { (name, intent) -> name to intent.getIntExtra("n", -1) }
        received.clear()
        return got.sortedBy { it.first }
    }

    /** A broadcast the archive sends itself: to its own receivers by name, by package, or by filter for targets below 26. */
    @Test
    fun aGuestBroadcastReachesItsReceiversOnce() {
        var reached = 0
        forAll(1200) { random ->
            val target = random.nextInt(21, 34)
            val world = World(random, receivers(random, OWN_ACTIONS, 2), target)
            repeat(3) {
                world.toggle(random)
                val intent = intent(random, OWN_ACTIONS)
                val address = random.nextInt(5)
                when (address) {
                    0 -> intent.setPackage(GUEST)
                    1 -> intent.setPackage("com.example.other")
                    2 -> intent.setClassName(GUEST, world.receivers.random(random).type.name)
                    3 -> intent.setClassName("com.example.other", world.receivers.random(random).type.name)
                }
                val registeredOnly = random.nextInt(5) == 0 && address != 2
                if (registeredOnly) intent.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY)
                val expected = when (address) {
                    1, 3 -> emptyList()
                    2 -> world.receivers.filter { it.type.name == intent.component!!.className }
                    0 -> if (registeredOnly) emptyList() else world.matching(intent)
                    // Android 8's background rule: no implicit broadcast for a manifest receiver.
                    else -> if (registeredOnly || target >= 26) emptyList() else world.matching(intent)
                }.filter(world::enabled).map { it.type.name to intent.getIntExtra("n", 0) }.sortedBy { it.first }
                val rest = GuestReceivers.send(intent)
                assertEquals("$intent, target $target", expected, drain())
                reached += expected.size
                when (address) {
                    0 -> assertEquals(BuildConfig.APPLICATION_ID, rest!!.`package`)
                    2 -> assertNull("an archive's receiver is not the platform's", rest)
                    else -> assertSame(intent, rest)
                }
                assertEquals("the sender's own intent is left alone", if (address == 0) GUEST else intent.`package`, intent.`package`)
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("deliveries: $reached", reached > 300)
    }

    /**
     * A query for the receivers of an intent finds what Android finds for an
     * installed package: each of the archive's once, by the first filter that
     * takes it, the highest priority first; in the archive's package nobody
     * else's; and never the container, or a second archive the phone has.
     */
    @Test
    fun aQueryFindsTheReceiversOfAnInstalledPackage() {
        val phone = shadowOf(app.packageManager)
        for (name in listOf(OTHER, HOST, GUEST)) {
            val component = ComponentName(name, "$name.Phones")
            phone.addReceiverIfNotPresent(component)
            phone.addIntentFilterForReceiver(component, IntentFilter("go"))
        }
        var found = 0
        forAll(1200) { random ->
            val made = receivers(random, OWN_ACTIONS, 3).map { receiver ->
                Receiver(receiver.type, receiver.enabled, receiver.filters.map {
                    val categories = if (random.nextInt(3) == 0) it.categories + Intent.CATEGORY_DEFAULT else it.categories
                    Filter(it.actions, categories, it.data, random.nextInt(-2, 3))
                })
            }
            val world = World(random, made, random.nextInt(14, 35))
            repeat(3) {
                world.toggle(random)
                val intent = intent(random, OWN_ACTIONS)
                if (random.nextInt(5) == 0) intent.action = null
                intent.setPackage(listOf(GUEST, GUEST, null, null, OTHER).random(random))
                var flags = 0
                for (flag in listOf(PackageManager.MATCH_DEFAULT_ONLY, PackageManager.MATCH_DISABLED_COMPONENTS, PackageManager.GET_RESOLVED_FILTER)) {
                    if (random.nextInt(3) == 0) flags = flags or flag
                }
                // Android looks an intent without a package up by its action, type or scheme.
                val lost = intent.`package` == null && intent.action == null && intent.type == null && intent.scheme == null
                val own = if (intent.`package` == OTHER || lost) emptyList() else made
                    .filter { flags and PackageManager.MATCH_DISABLED_COMPONENTS != 0 || world.enabled(it) }
                    .mapNotNull { receiver ->
                        receiver.filters.firstOrNull {
                            (flags and PackageManager.MATCH_DEFAULT_ONLY == 0 || Intent.CATEGORY_DEFAULT in it.categories) &&
                                it.platform().match(intent.action, intent.type, intent.scheme, intent.data, intent.categories, "") >= 0
                        }?.let { receiver.type.name to it.priority }
                    }.sortedByDescending { it.second }
                val answer = world.manager.queryBroadcastReceivers(intent, flags)
                val ours = answer.filter { it.activityInfo.packageName == GUEST }
                val asked = "$intent, flags $flags"
                assertEquals(asked, own, ours.map { it.activityInfo.name to it.priority })
                for (one in ours) {
                    assertEquals("$asked, the filter", flags and PackageManager.GET_RESOLVED_FILTER != 0, one.filter != null)
                    assertEquals(GUEST, one.activityInfo.applicationInfo.packageName)
                }
                assertTrue("$asked: the container is in the answer", answer.none { it.activityInfo.packageName == HOST })
                assertEquals("$asked, by priority", answer.map { it.priority }.sortedDescending(), answer.map { it.priority })
                val others = answer.count { it.activityInfo.packageName == OTHER }
                when {
                    intent.`package` == GUEST -> assertEquals("$asked: another app's in the archive's package", 0, others)
                    intent.action == "go" && intent.data == null && intent.type == null && intent.categories == null &&
                        flags and PackageManager.MATCH_DEFAULT_ONLY == 0 -> assertEquals("$asked: the phone's other apps", 1, others)
                }
                found += own.size
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("found: $found", found > 500)
    }

    /** The platform's own sending: one call for each registered receiver object with a filter that matches (BroadcastQueue.allowFilterResult). */
    private fun phoneSends(intent: Intent) = shadowOf(app).registeredReceivers
        .filter { it.intentFilter.match(intent.action, intent.type, intent.scheme, intent.data, intent.categories, "") >= 0 }
        .map { it.broadcastReceiver }.distinct().forEach { it.onReceive(app, Intent(intent)) }

    /**
     * What the phone itself sends, by target SDK: from 26 on only the exempt
     * broadcasts, CONNECTIVITY_CHANGE only below 24, and boot never, since the
     * phone did not just start.
     */
    @Test
    fun aPhoneBroadcastFollowsTheTargetSdk() {
        var reached = 0
        forAll(1200) { random ->
            val target = random.nextInt(21, 34)
            val world = World(random, receivers(random, PHONE_ACTIONS.keys.toList(), 1), target)
            repeat(3) {
                world.toggle(random)
                val intent = intent(random, PHONE_ACTIONS.keys.toList())
                val registeredOnly = random.nextInt(5) == 0
                if (registeredOnly) intent.addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY)
                val expected = world.matching(intent)
                    .filter { target < PHONE_ACTIONS.getValue(intent.action!!) && !registeredOnly && world.enabled(it) }
                    .map { it.type.name to intent.getIntExtra("n", 0) }.sortedBy { it.first }
                phoneSends(intent)
                assertEquals("$intent, target $target", expected, drain())
                reached += expected.size
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("deliveries: $reached", reached > 50)
    }

    /** Text as games put it in their intents, empty or missing now and then. */
    private fun token(random: Random, odd: Boolean): String? = when {
        random.nextInt(3) == 0 -> null
        odd -> listOf("", "a", "b", "a|b", "|", "a|", "|b").random(random)
        else -> listOf("a", "b").random(random)
    }

    /** An intent for the archive itself. [odd] allows the characters and the package names that tell two apart. */
    private fun ownIntent(random: Random, odd: Boolean) = Intent(token(random, odd)).apply {
        if (!odd || random.nextBoolean()) {
            setClassName(GUEST, listOf(ReceiverA::class.java, ReceiverB::class.java).random(random).name)
            if (odd && random.nextBoolean()) setPackage(GUEST)
        } else {
            setPackage(GUEST)
        }
        val data = token(random, odd)?.let { Uri.parse("x:$it") }
        val type = token(random, odd)
        if (random.nextBoolean()) setDataAndType(data, type)
        if (random.nextBoolean()) setIdentifier(token(random, odd))
        if (random.nextInt(3) == 0) token(random, odd)?.let(::addCategory)
        if (random.nextInt(3) == 0) token(random, odd)?.let(::addCategory)
        putExtra("n", random.nextInt(100))
    }

    private fun identity(cases: Int, odd: Boolean) {
        var twins = 0
        forAll(cases) { random ->
            val first = ownIntent(random, odd)
            val second = ownIntent(random, odd)
            val same = first.filterEquals(second)
            if (same) twins++
            for (wrap in listOf(GuestReceivers::pendingIntent, GuestReceivers::servicePendingIntent)) {
                assertEquals("$first and $second", same, wrap(GUEST, first)!!.filterEquals(wrap(GUEST, second)))
            }
            assertTrue(!GuestReceivers.pendingIntent(GUEST, first)!!.filterEquals(GuestReceivers.servicePendingIntent(GUEST, first)))
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("equal pairs: $twins", twins in 5..cases / 2)
    }

    /** Android tells PendingIntents apart by Intent.filterEquals; ours carry the archive's intent inside and are told apart the same way. */
    @Test
    fun twoPendingIntentsAreOneWhenTheirIntentsAre() = identity(3000, odd = false)

    /** The same with empty and missing parts, a package beside a class, and any character in them. */
    @Test
    fun differentIntentsNeverShareAPendingIntent() = identity(6000, odd = true)

    /** FLAG_NO_CREATE finds what the archive made before, and a cancelled one is gone. */
    @Test
    fun aPendingIntentIsFoundAgain() = forAll(300) { random ->
        val world = World(random, emptyList(), 30)
        val made = ArrayList<Triple<Int, Intent, PendingIntent>>()
        fun find(code: Int, intent: Intent) = made.firstOrNull { it.first == code && it.second.filterEquals(intent) }
        repeat(random.nextInt(2, 10)) {
            val code = random.nextInt(2)
            val intent = ownIntent(random, odd = false)
            val before = find(code, intent)
            val found = GuestPendingIntents.getBroadcast(world.application, code, intent, PendingIntent.FLAG_NO_CREATE)
            assertEquals("$code $intent in $made", before != null, found != null)
            if (before != null && random.nextBoolean()) {
                found!!.cancel()
                made -= before
            } else if (before == null) {
                made += Triple(code, intent, GuestPendingIntents.getBroadcast(world.application, code, intent, 0)!!)
            }
        }
        made.forEach { it.third.cancel() }
    }

    /** A PendingIntent that fires hands the archive's receiver its own intent, the sender's extras on top, once. */
    @Test
    fun aPendingIntentFiresOnce() {
        var fired = 0
        forAll(300) { random ->
            val world = World(random, receivers(random, OWN_ACTIONS, 2), random.nextInt(21, 34))
            val intent = intent(random, OWN_ACTIONS)
            if (random.nextBoolean()) intent.setPackage(GUEST) else intent.setClassName(GUEST, world.receivers.random(random).type.name)
            val wrapper = GuestReceivers.pendingIntent(GUEST, intent)!!
            val sent = Intent(wrapper)
            val filled = random.nextBoolean()
            if (filled) sent.putExtra("fill", "in").putExtra("n", 500)
            GuestReceivers.fromPendingIntent(sent, GuestBroadcastReceiver())
            shadowOf(Looper.getMainLooper()).idle()
            val expected = if (intent.component != null) world.receivers.filter { it.type.name == intent.component!!.className } else world.matching(intent)
            assertEquals("$intent", expected.filter(world::enabled).map { it.type.name }.sorted(), received.map { it.first }.sorted())
            for ((name, got) in received) {
                assertEquals(ComponentName(GUEST, name), got.component)
                assertEquals(intent.action, got.action)
                assertEquals(intent.data, got.data)
                assertEquals(intent.type, got.type)
                assertEquals(if (filled) setOf("n", "fill") else setOf("n"), got.extras!!.keySet())
                assertEquals(if (filled) 500 else intent.getIntExtra("n", 0), got.getIntExtra("n", 0))
                fired++
            }
            received.clear()
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("fired: $fired", fired > 100)
    }

    /** getService and getForegroundService make two PendingIntents of one intent, and each starts the service its own way. */
    @Test
    fun aServicePendingIntentStartsItsOwnWay() = forAll(300) { random ->
        val world = World(random, emptyList(), 30)
        val intent = ownIntent(random, odd = false)
        val ways = listOf(false, true).associateWith { promised ->
            val made = if (promised) {
                GuestPendingIntents.getForegroundService(world.application, 0, intent, PendingIntent.FLAG_IMMUTABLE)
            } else {
                GuestPendingIntents.getService(world.application, 0, intent, PendingIntent.FLAG_IMMUTABLE)
            }
            shadowOf(made!!).savedIntent
        }
        assertTrue("two PendingIntents for $intent", !ways.getValue(false).filterEquals(ways.getValue(true)))
        for (promised in listOf(false, true).shuffled(random)) {
            // Each firing reaches the process as a parcel, so with an intent of its own inside.
            val parcel = Parcel.obtain()
            ways.getValue(promised).writeToParcel(parcel, 0)
            parcel.setDataPosition(0)
            val sent = Intent.CREATOR.createFromParcel(parcel)
            parcel.recycle()
            val filled = random.nextBoolean()
            if (filled) sent.putExtra("fill", "in")
            GuestReceivers.fromPendingIntent(sent, GuestBroadcastReceiver())
            val (foreground, got) = started.single()
            started.clear()
            assertEquals("promise of a notification", promised, foreground)
            assertTrue("$got is $intent", got.filterEquals(intent))
            assertEquals(if (filled) setOf("n", "fill") else setOf("n"), got.extras!!.keySet().toSet())
        }
    }

    /** One broadcast of the phone calls a receiver once, however many of its filters it matches. */
    @Test
    fun twoFiltersAreOneDelivery() = forAll(100) { random ->
        val action = "android.intent.action.TIME_SET"
        val filters = List(random.nextInt(1, 4)) { Filter(listOf(action), listOf("c1", "c2").take(random.nextInt(3)), null) }
        val world = World(random, listOf(Receiver(ReceiverA::class.java, true, filters)), 30)
        phoneSends(Intent(action).putExtra("n", 1))
        assertEquals("${filters.size} filters", world.matching(Intent(action)).map { it.type.name to 1 }, drain())
    }

    /** A receiver permission only the platform knows is asked of the platform; one the archive defines keeps the broadcast inside. */
    @Test
    fun aGuestPermissionKeepsABroadcastInside() = forAll(300) { random ->
        val permission = listOf(null, "android.permission.INTERNET", "$GUEST.permission.C2D_MESSAGE", "other").random(random)
        val intent = Intent("go").apply {
            when (random.nextInt(3)) {
                0 -> setPackage("com.example.x")
                1 -> setClassName("com.example.x", "Y")
            }
        }
        val open = intent.component == null && intent.`package` == null
        val (sent, asked) = GuestReceivers.permission(intent, permission)
        if (permission == null || permission.startsWith("android.")) {
            assertSame(intent, sent)
            assertEquals(permission, asked)
        } else {
            assertNull("no app holds it", asked)
            assertTrue("$sent stays inside", !open || sent.`package` == BuildConfig.APPLICATION_ID)
            assertNull("the sender's intent is left alone", intent.`package`.takeIf { open })
        }
    }

    /** A PendingIntent the platform is asked for in the archive's name is made for the container, with each intent sent where it can arrive. */
    @Test
    fun aSenderIsMadeForTheContainer() = forAll(1000) { random ->
        val type = random.nextInt(1, 5)
        val sender = listOf(GUEST, BuildConfig.APPLICATION_ID, "com.example.other").random(random)
        val intents = Array(random.nextInt(1, 4)) { if (random.nextBoolean()) ownIntent(random, odd = false) else Intent("go").setPackage(listOf(null, "com.x").random(random)) }
        val types = Array(intents.size) { "text/plain" as String? }
        val args = arrayOf<Any?>(type, sender, null, null, null, 7, intents.copyOf(), types.copyOf(), 0, null, 0)
        val given = args.copyOf()
        GuestActivityManager.sendAsContainer(GUEST, args)
        if (sender != GUEST) {
            for (index in args.indices) assertSame(given[index], args[index])
            return@forAll
        }
        assertEquals(BuildConfig.APPLICATION_ID, args[1])
        val sent = args[6] as Array<*>
        val kinds = args[7] as Array<*>
        for ((index, intent) in intents.withIndex()) {
            val out = sent[index] as Intent
            val own = intent.component?.packageName == GUEST
            // 1 is a broadcast and 2 an activity (ActivityManager.INTENT_SENDER_*); a service's is made elsewhere.
            if (own && type <= 2) {
                assertEquals("$type $intent", BuildConfig.APPLICATION_ID, out.component?.packageName)
                assertNull("the type belongs to the intent inside", kinds[index])
                assertEquals(if (type == 1) GuestBroadcastReceiver::class.java.name else MainActivity::class.java.name, out.component?.className)
            } else {
                assertSame(intent, out)
                assertEquals("text/plain", kinds[index])
            }
            assertSame("the caller's array", intent, (given[6] as Array<*>)[index])
        }
        assertNotNull(args[6])
    }

    /** An activity start with no class: the archive's own by its package, or by an action of its own that no installed app answers. */
    @Test
    fun anImplicitStartFindsTheArchivesActivity() {
        var own = 0
        forAll(2000) { random ->
            val activities = List(3) { "$GUEST.Activity$it" }.associateWith {
                List(random.nextInt(3)) {
                    val made = filter(random, OWN_ACTIONS + Intent.ACTION_VIEW)
                    if (random.nextInt(3) > 0) Filter(made.actions, made.categories + Intent.CATEGORY_DEFAULT, made.data) else made
                }
            }
            val intent = intent(random, OWN_ACTIONS + Intent.ACTION_VIEW)
            val named = listOf(null, null, GUEST, BuildConfig.APPLICATION_ID, "com.example.other").random(random)
            intent.setPackage(named)
            val answered = random.nextInt(3) == 0
            val found = GuestLauncher.implicitArchiveActivity(
                intent, GUEST, BuildConfig.APPLICATION_ID, activities.mapValues { (_, filters) -> filters.map { it.platform() } },
            ) { answered }
            val takes = activities.filterValues { filters ->
                filters.any { filter ->
                    // startActivity asks for the default category as well.
                    Intent.CATEGORY_DEFAULT in filter.categories &&
                        filter.platform().match(intent.action, intent.type, intent.scheme, intent.data, intent.categories, "") >= 0
                }
            }.keys
            val ours = when (named) {
                null -> !intent.action!!.startsWith("android.") && !answered
                GUEST, BuildConfig.APPLICATION_ID -> true
                else -> false
            }
            if (ours && takes.isNotEmpty()) {
                own++
                assertTrue("$intent: $found of $takes", found in takes)
            } else {
                assertNull("$intent, answered $answered", found)
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("starts in the archive: $own", own > 100)
    }

    private companion object {
        // The test's own package, so the receivers' class names are the archive's.
        const val GUEST = "dev.armbat"
        const val HOST = "dev.armbat.host"
        const val OTHER = "com.example.other"
        val OWN_ACTIONS = listOf("go", "stop", "$GUEST.TICK")

        /** Broadcasts of the phone and the target SDK from which a manifest receiver no longer gets them (developer.android.com, "implicit broadcast exceptions"). */
        val PHONE_ACTIONS = mapOf(
            "android.intent.action.TIME_SET" to 99,
            "android.intent.action.LOCALE_CHANGED" to 99,
            "android.intent.action.USER_PRESENT" to 26,
            "android.intent.action.ACTION_POWER_CONNECTED" to 26,
            "android.net.conn.CONNECTIVITY_CHANGE" to 24,
            "android.intent.action.BOOT_COMPLETED" to 0,
        )
        var apks = 0

        /** [application] as aapt compiles it, with its attributes in Android's namespace, which [document] leaves out. */
        fun androidManifest(application: Node): ByteArray {
            // The first strings of the pool are the root's: its name, then this attribute and its value.
            val plain = document(element("manifest", mapOf("ns" to "http://schemas.android.com/apk/res/android"), application))
            // Android reads chunks that begin at a multiple of four alone; the pool is the first one, at 8.
            val pool = ByteBuffer.wrap(plain).order(ByteOrder.LITTLE_ENDIAN).getInt(12)
            val bytes = plain.copyOf(8 + pool) + ByteArray(-pool and 3) + plain.copyOfRange(8 + pool, plain.size)
            val data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            data.putInt(4, bytes.size).putInt(12, pool + (-pool and 3))
            var at = 8
            while (at < bytes.size) {
                if (data.getShort(at).toInt() == 0x0102) {
                    for (index in 0 until data.getShort(at + 28)) data.putInt(at + 36 + 20 * index, 2)
                }
                at += data.getInt(at + 4)
            }
            return bytes
        }
    }
}
