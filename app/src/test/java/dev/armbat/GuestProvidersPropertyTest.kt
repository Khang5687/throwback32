// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.ComponentName
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.ProviderInfo
import android.net.Uri
import android.os.Binder
import android.os.IBinder
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import kotlin.random.Random

private val created = ArrayList<String>()

/** A provider of the archive that writes down that it started; one kind throws, as a broken SDK does. */
internal open class NotingProvider : ContentProvider() {
    override fun onCreate(): Boolean {
        created += javaClass.name
        assertSame("the provider sees the archive's Application", GuestProvidersPropertyTest.running, context)
        return true
    }
    override fun getType(uri: Uri): String = javaClass.name
    override fun query(uri: Uri, p: Array<String>?, s: String?, a: Array<String>?, o: String?) = null
    override fun insert(uri: Uri, values: ContentValues?) = null
    override fun delete(uri: Uri, s: String?, a: Array<String>?) = 0
    override fun update(uri: Uri, values: ContentValues?, s: String?, a: Array<String>?) = 0
}

internal class ProviderA : NotingProvider()
internal class ProviderB : NotingProvider()
internal class ProviderC : NotingProvider()
internal class ProviderD : NotingProvider()
internal class BrokenProvider : NotingProvider() {
    override fun onCreate(): Boolean = throw IllegalStateException("an SDK without its keys")
}

/** The archive's providers start as Android starts an installed app's: this process's, the enabled ones, by initOrder and then the manifest's order. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestProvidersPropertyTest {
    private val app = RuntimeEnvironment.getApplication()

    @Before
    fun setUp() {
        shadowOf(app.packageManager).installPackage(PackageInfo().apply {
            packageName = HOST
            applicationInfo = ApplicationInfo().apply { packageName = HOST }
        })
    }

    @After
    fun reset() {
        install(emptyList(), GUEST)
        GuestProviders.connector = null
        running = null
        created.clear()
    }

    private class Declared(val info: ProviderInfo, val authorities: List<String>, val state: Int) {
        val enabled = if (state == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT) info.enabled else state == PackageManager.COMPONENT_ENABLED_STATE_ENABLED
        val works = info.name != BrokenProvider::class.java.name
    }

    private var turn = 0

    private fun install(declared: List<Declared>, process: String) {
        val path = "/games/providers.apk"
        val info = ApplicationInfo().apply { packageName = GUEST }
        shadowOf(app.packageManager).setPackageArchiveInfo(path, PackageInfo().apply {
            packageName = GUEST
            applicationInfo = info
            providers = declared.map { it.info }.toTypedArray()
        })
        val guests = GuestPackageManager(app.packageManager, info, path, null, HOST, java.io.File(app.cacheDir, "components${turn++}"))
        for (one in declared) if (one.state != 0) guests.setComponentEnabledSetting(ComponentName(GUEST, one.info.name), one.state, 0)
        val application = Application()
        GuestLauncher.attachBaseContext(application, object : ContextWrapper(app) {
            override fun getPackageName() = GUEST
            override fun getPackageManager(): PackageManager = guests
            override fun getApplicationInfo() = info
            override fun getApplicationContext(): Context = application
        })
        running = application
        GuestProviders.install(application, javaClass.classLoader!!, process)
    }

    private fun declared(random: Random): List<Declared> {
        val types = listOf(ProviderA::class.java, ProviderB::class.java, ProviderC::class.java, ProviderD::class.java, BrokenProvider::class.java)
        return types.shuffled(random).take(random.nextInt(1, 6)).map { type ->
            val authorities = List(random.nextInt(1, 3)) { "$GUEST.${type.simpleName}$it" }
            Declared(
                ProviderInfo().apply {
                    packageName = GUEST
                    name = type.name
                    authority = authorities.joinToString(";")
                    processName = if (random.nextInt(3) > 0) GUEST else "$GUEST:far"
                    initOrder = random.nextInt(-1, 3) * 100
                    enabled = random.nextInt(5) > 0
                },
                authorities,
                if (random.nextInt(4) == 0) random.nextInt(1, 3) else 0,
            )
        }
    }

    @Test
    fun providersStartInThePhonesOrder() = forAll(300) { random ->
        val declared = declared(random)
        val process = if (random.nextInt(4) > 0) GUEST else "$GUEST:far"
        created.clear()
        install(declared, process)
        // Repeatedly take the first of the highest order left.
        val left = declared.filterTo(ArrayList()) { it.enabled && it.info.processName == process }
        val expected = ArrayList<String>()
        while (left.isNotEmpty()) {
            val top = left.first { one -> left.none { it.info.initOrder > one.info.initOrder } }
            left -= top
            if (top.works) expected += top.info.name
        }
        assertEquals(expected, created)
        for (one in declared) for (authority in one.authorities) {
            val here = one.enabled && one.works && one.info.processName == process
            assertEquals(authority, one.enabled, GuestProviders.declares(authority))
            for (name in listOf(authority, "0@$authority")) {
                assertEquals(name, if (here) one.info.name else null, if (here) GuestProviders.transport(name)?.let { typeOf(it, authority) } else null)
                if (!one.enabled) assertNull(name, GuestProviders.transport(name))
            }
        }
        assertNull(GuestProviders.transport("com.other.provider"))
        assertTrue(!GuestProviders.declares("com.other.provider"))
    }

    /** What the provider behind a transport says it is. The transport class is not public API, so it is asked by name. */
    private fun typeOf(transport: Any, authority: String): String {
        val uri = Uri.parse("content://$authority/x")
        val outer = transport.javaClass.getDeclaredMethod("getContentProvider").apply { isAccessible = true }.invoke(transport)
        return (outer as ContentProvider).getType(uri)!!
    }

    /** A provider in another process is asked for once, again only after that process died, and never when it is this process's own. */
    @Test
    fun aFarProviderIsConnectedOncePerLife() = forAll(300) { random ->
        val declared = declared(random)
        install(declared, GUEST)
        var asked = 0
        val alive = HashMap<String, IBinder>()
        var reachable = true
        GuestProviders.connector = { process, _ ->
            asked++
            assertEquals("$GUEST:far", process)
            if (reachable) Binder() else null
        }
        val far = declared.filter { it.enabled && it.info.processName != GUEST }.flatMap { it.authorities }
        repeat(10) {
            val one = declared.random(random)
            val authority = one.authorities.random(random)
            reachable = random.nextInt(4) > 0
            val before = asked
            if (random.nextInt(4) == 0 && alive.isNotEmpty()) {
                val dead = alive.keys.random(random)
                GuestProviders.forget(alive.remove(dead)!!)
                return@repeat
            }
            val binder = GuestProviders.binder(authority)
            if (authority !in far) {
                assertEquals(before, asked)
            } else if (authority in alive) {
                assertSame(alive[authority], binder)
                assertEquals("connected already", before, asked)
            } else {
                assertEquals(before + 1, asked)
                assertEquals(reachable, binder != null)
                if (binder != null) alive[authority] = binder
            }
        }
    }

    internal companion object {
        // The test's own package, so the class names are the archive's.
        const val GUEST = "dev.armbat"
        const val HOST = "dev.armbat.host"
        var running: Application? = null
    }
}
