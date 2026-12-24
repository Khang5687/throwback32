// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.IntentFilter
import android.content.ServiceConnection
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.ServiceInfo
import android.hardware.display.DisplayManager
import android.os.IBinder
import android.os.Looper
import android.view.Display
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * A game's service calls answer as on a phone it is installed on: Chroisen2 unbinds a connection whose bind was refused,
 * Garden Rescue starts a service by its action alone, which Android takes from an app that targets below 21.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestServiceCallsPropertyTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val app = RuntimeEnvironment.getApplication()

    private class Quiet : Service() {
        override fun onBind(intent: Intent): IBinder? = null
    }

    private class Connection : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, service: IBinder) = Unit
        override fun onServiceDisconnected(name: ComponentName) = Unit
    }

    /**
     * ContextImpl and LoadedApk for an app that targets [target]: bindService notes the connection first, then judges the
     * intent, then asks the system, which has [found].
     */
    private class Phone(base: Context, private val target: Int, private val found: (Intent) -> ComponentName?) : ContextWrapper(base) {
        private val noted = HashSet<ServiceConnection>()
        var asked: ComponentName? = null

        private fun ask(service: Intent): ComponentName? {
            require(service.component != null || service.`package` != null || target < 21) { "Service Intent must be explicit: $service" }
            return found(service).also { asked = it }
        }

        override fun startService(service: Intent): ComponentName? = ask(service)
        override fun startForegroundService(service: Intent): ComponentName? = ask(service)
        override fun stopService(service: Intent): Boolean = ask(service) != null
        override fun bindService(service: Intent, conn: ServiceConnection, flags: Int): Boolean {
            noted += conn
            return ask(service) != null
        }

        override fun unbindService(conn: ServiceConnection) =
            require(noted.remove(conn)) { "Service not registered: $conn" }
    }

    private fun answer(call: () -> Any?): Any? = try {
        call()
    } catch (refused: IllegalArgumentException) {
        "refused: ${refused.message!!.substringBefore(':')}"
    }

    @Test
    fun aServiceCallAnswersAsOnAPhone() {
        val host = Robolectric.buildActivity(Activity::class.java).create().get()
        val other = ComponentName("com.example.other", "com.example.other.Works")
        shadowOf(app.packageManager).addServiceIfNotPresent(other)
        shadowOf(app.packageManager).addIntentFilterForService(other, IntentFilter("other.WORK"))
        val own = ComponentName(GUEST, "$GUEST.Sync")
        val file = File(folder.root, "game.apk")
        val filter = element("intent-filter", element("action", mapOf("name" to "own.SYNC")))
        ZipOutputStream(file.outputStream()).use { zip ->
            zip.putNextEntry(ZipEntry("AndroidManifest.xml"))
            zip.write(androidManifest(element("application", element("service", mapOf("name" to own.className), filter))))
        }
        val tried = HashMap<String, Int>()
        forAll(400) { random ->
            val target = random.nextInt(9, 37)
            val archive = ApplicationInfo().apply {
                packageName = GUEST
                targetSdkVersion = target
            }
            shadowOf(app.packageManager).setPackageArchiveInfo(file.path, PackageInfo().apply {
                packageName = GUEST
                applicationInfo = archive
                services = arrayOf(ServiceInfo().apply {
                    packageName = GUEST
                    name = own.className
                    enabled = true
                })
            })
            // The container targets 36, and the system knows the other app, not the archive.
            val below = Phone(host, 36) { if (it.component == other || it.action == "other.WORK") other else null }
            val game = GuestLauncher.GuestContext(
                below, app.resources, javaClass.classLoader!!, file.path, archive, null,
                host.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY), GUEST,
                startGuest = { false },
                services = GuestServices({ it.component?.takeIf { named -> named.packageName == GUEST } }, { _, _, _ -> Quiet() }),
                slots = GuestSlots(host, file.path, GUEST, GuestServiceProcesses.read(host, file.path), ownProcess = null),
                guestResourcesFor = { null },
            )
            // The phone the game is installed on. It has no Google services.
            val phone = Phone(host, target) {
                when {
                    it.component != null -> it.component.takeIf { named -> named == own || named == other }
                    it.action == "own.SYNC" && it.`package` in listOf(null, GUEST) -> own
                    it.action == "other.WORK" && it.`package` in listOf(null, other.packageName) -> other
                    else -> null
                }
            }
            val connections = List(3) { Connection() }
            repeat(random.nextInt(1, 14)) {
                val (name, service) = listOf(
                    "own by name" to Intent().setComponent(own),
                    "own by action" to Intent("own.SYNC"),
                    "own by package" to Intent("own.SYNC").setPackage(GUEST),
                    "other by name" to Intent().setComponent(other),
                    "other by action" to Intent("other.WORK"),
                    "nobody by action" to Intent("com.amazon.testclient.iap.appUserId"),
                    "nobody by package" to Intent("own.SYNC").setPackage("com.example.gone"),
                    "Google by package" to Intent("com.android.vending.billing.InAppBillingService.BIND").setPackage("com.android.vending"),
                ).random(random)
                val conn = connections.random(random)
                val (kind, call) = listOf<Pair<String, (Context) -> Any?>>(
                    "start" to { it.startService(Intent(service)) },
                    "start foreground" to { it.startForegroundService(Intent(service)) },
                    "stop" to { it.stopService(Intent(service)) },
                    "bind" to { it.bindService(Intent(service), conn, Context.BIND_AUTO_CREATE) },
                    "bind" to { it.bindService(Intent(service), conn, Context.BIND_AUTO_CREATE) },
                    "unbind" to { it.unbindService(conn) },
                    "unbind" to { it.unbindService(conn) },
                ).random(random)
                val want = answer { call(phone) }
                val got = answer { call(game) }
                assertEquals("$kind $name, target $target", want, got)
                if (kind != "unbind") tried.merge("$name $want", 1, Int::plus)
                shadowOf(Looper.getMainLooper()).idle()
            }
        }
        if (System.getenv("TB32_PROP_SEEDS").isNullOrEmpty()) assertTrue("$tried", tried.size > 12)
    }

    private companion object {
        const val GUEST = "com.example.game"
    }
}
