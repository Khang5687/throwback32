// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.ActivityInfo
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.PackageManager.NameNotFoundException
import android.content.pm.ProviderInfo
import android.content.pm.ServiceInfo
import android.os.IBinder
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * The container presents a phone without Google Play: the Play Store, Play
 * services and the services framework are not installed, whatever the real
 * phone has. These run the guest's package manager, context and content
 * resolver against a platform where all four packages ARE installed (with a
 * billing service, a token receiver, the Gservices and Phenotype providers and
 * a launcher activity), so any query kind that reaches the platform unfiltered
 * fails here instead of handing a guest the phone's own Play.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class NoPlayTest {
    private lateinit var app: Application
    private lateinit var packages: PackageManager

    @Before
    fun installPlay() {
        app = RuntimeEnvironment.getApplication()
        val shadow = shadowOf(app.packageManager)
        for (name in ABSENT) {
            shadow.installPackage(playPackage(name))
        }
        shadow.addServiceIfNotPresent(ComponentName(VENDING, BILLING_SERVICE))
        shadow.addIntentFilterForService(
            ComponentName(VENDING, BILLING_SERVICE),
            android.content.IntentFilter(BILLING_ACTION),
        )
        shadow.addReceiverIfNotPresent(ComponentName(GMS, TOKEN_RECEIVER))
        shadow.addIntentFilterForReceiver(
            ComponentName(GMS, TOKEN_RECEIVER),
            android.content.IntentFilter(TOKEN_ACTION),
        )
        shadow.addActivityIfNotPresent(ComponentName(VENDING, STORE_ACTIVITY))
        shadow.addIntentFilterForActivity(
            ComponentName(VENDING, STORE_ACTIVITY),
            android.content.IntentFilter(Intent.ACTION_VIEW).apply {
                addCategory(Intent.CATEGORY_DEFAULT)
                addDataScheme("market")
            },
        )
        packages = GuestPackageManager(app.packageManager, null, "/nonexistent.apk", null, app.packageName, app.cacheDir)
    }

    private fun playPackage(name: String): PackageInfo {
        val application = ApplicationInfo()
        application.packageName = name
        application.uid = 10_000 + ABSENT.indexOf(name)
        application.enabled = true
        val info = PackageInfo()
        info.packageName = name
        info.applicationInfo = application
        info.versionCode = 1
        if (name == GSF) {
            info.providers = arrayOf(provider(name, GSERVICES))
        }
        if (name == GMS) {
            info.providers = arrayOf(provider(name, PHENOTYPE))
        }
        return info
    }

    private fun provider(owner: String, authority: String): ProviderInfo {
        val provider = ProviderInfo()
        provider.packageName = owner
        provider.name = "$owner.Provider"
        provider.authority = authority
        provider.enabled = true
        provider.exported = true
        return provider
    }

    private fun assertNotInstalled(name: String, query: () -> Any?) {
        try {
            query()
            fail("$name answered as installed")
        } catch (expected: NameNotFoundException) {
        }
    }

    @Test
    fun theFakeStoreIsVisibleToThePlatform() {
        // The premise of every other test: unfiltered, the platform finds Play.
        assertEquals(VENDING, app.packageManager.getPackageInfo(VENDING, 0).packageName)
        assertEquals(1, app.packageManager.queryIntentServices(Intent(BILLING_ACTION), 0).size)
    }

    @Test
    fun packageQueriesSayNotInstalled() {
        for (name in ABSENT) {
            assertNotInstalled(name) { packages.getPackageInfo(name, 0) }
            assertNotInstalled(name) { packages.getPackageInfo(name, PackageManager.GET_SIGNATURES) }
            assertNotInstalled(name) { packages.getApplicationInfo(name, 0) }
            assertNotInstalled(name) { packages.getPackageUid(name, 0) }
            assertNotInstalled(name) { packages.getPackageGids(name) }
            assertNotInstalled(name) { packages.getApplicationIcon(name) }
            assertNotInstalled(name) { packages.getResourcesForApplication(name) }
            assertNull(packages.getLaunchIntentForPackage(name))
            assertEquals(
                PackageManager.SIGNATURE_UNKNOWN_PACKAGE,
                packages.checkSignatures(app.packageName, name),
            )
            assertEquals(
                PackageManager.PERMISSION_DENIED,
                packages.checkPermission("com.google.android.c2dm.permission.SEND", name),
            )
            try {
                packages.getInstallerPackageName(name)
                fail("$name has an installer")
            } catch (expected: IllegalArgumentException) {
            }
            try {
                packages.getApplicationEnabledSetting(name)
                fail("$name has an enabled state")
            } catch (expected: IllegalArgumentException) {
            }
        }
    }

    @Test
    fun componentQueriesSayNotInstalled() {
        assertNotInstalled("billing service") {
            packages.getServiceInfo(ComponentName(VENDING, BILLING_SERVICE), 0)
        }
        assertNotInstalled("store activity") {
            packages.getActivityInfo(ComponentName(VENDING, STORE_ACTIVITY), 0)
        }
        assertNotInstalled("token receiver") {
            packages.getReceiverInfo(ComponentName(GMS, TOKEN_RECEIVER), 0)
        }
        assertNotInstalled("gservices provider") {
            packages.getProviderInfo(ComponentName(GSF, "$GSF.Provider"), 0)
        }
        try {
            packages.getComponentEnabledSetting(ComponentName(VENDING, BILLING_SERVICE))
            fail("the billing service has an enabled state")
        } catch (expected: IllegalArgumentException) {
        }
    }

    @Test
    fun listsAndResolvesLeaveThemOut() {
        assertTrue(packages.getInstalledPackages(0).none { it.packageName in ABSENT })
        assertTrue(packages.getInstalledApplications(0).none { it.packageName in ABSENT })
        assertTrue(packages.queryIntentServices(Intent(BILLING_ACTION), 0).isEmpty())
        assertTrue(packages.queryIntentServices(Intent(BILLING_ACTION).setPackage(VENDING), 0).isEmpty())
        assertNull(packages.resolveService(Intent(BILLING_ACTION), 0))
        assertTrue(packages.queryBroadcastReceivers(Intent(TOKEN_ACTION), 0).isEmpty())
        val market = Intent(Intent.ACTION_VIEW, android.net.Uri.parse("market://details?id=x"))
        assertTrue(packages.queryIntentActivities(market, 0).none { it.activityInfo.packageName in ABSENT })
        val resolved = packages.resolveActivity(market, 0)
        assertTrue(resolved == null || resolved.activityInfo.packageName !in ABSENT)
        assertNull(packages.resolveContentProvider(GSERVICES, 0))
        assertNull(packages.resolveContentProvider(PHENOTYPE, 0))
        val uid = app.packageManager.getPackageInfo(GMS, 0).applicationInfo!!.uid
        assertNull(packages.getPackagesForUid(uid))
    }

    @Test
    fun contextRefusesTheirServicesAndBroadcasts() {
        val context = guestContext()
        val connection = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName, service: IBinder) = Unit
            override fun onServiceDisconnected(name: ComponentName) = Unit
        }
        val refused = listOf(
            Intent(BILLING_ACTION),
            Intent(BILLING_ACTION).setPackage(VENDING),
            Intent().setComponent(ComponentName(VENDING, BILLING_SERVICE)),
            Intent("com.google.android.gms.measurement.START").setPackage(GMS),
            Intent("com.google.android.finsky.BIND_GET_INSTALL_REFERRER_SERVICE"),
            Intent("com.google.android.finsky.ageverification.BIND").setPackage(VENDING),
            Intent("com.android.vending.licensing.ILicensingService"),
        )
        for (intent in refused) {
            assertFalse("bind $intent", context.bindService(intent, connection, Context.BIND_AUTO_CREATE))
            assertNull("start $intent", context.startService(intent))
            assertNull("start foreground $intent", context.startForegroundService(intent))
        }
        val shadow = shadowOf(app)
        assertTrue(shadow.boundServiceConnections.isEmpty())
        assertNull(shadow.nextStartedService)

        context.sendBroadcast(Intent(TOKEN_ACTION).setPackage(GMS))
        context.sendBroadcast(Intent(TOKEN_ACTION).setComponent(ComponentName(GMS, TOKEN_RECEIVER)))
        context.sendOrderedBroadcast(Intent(TOKEN_ACTION).setPackage(GMS), null)
        assertTrue(shadow.broadcastIntents.isEmpty())

        for (name in ABSENT) {
            assertNotInstalled(name) { context.createPackageContext(name, 0) }
        }
        assertTrue(context.packageManager is GuestPackageManager)
    }

    @Test
    fun gservicesAndPhenotypeAreUnknownAuthorities() {
        val other = playPackage(OTHER)
        other.providers = arrayOf(provider(OTHER, OTHER_AUTHORITY))
        shadowOf(app.packageManager).installPackage(other)
        val platform = RecordingResolver(app)
        val resolver = GuestContentResolver(app, platform)
        for (authority in listOf(GSERVICES, PHENOTYPE, "0@$GSERVICES")) {
            assertNull(authority, resolver.acquireProvider(app, authority))
            assertNull(authority, resolver.acquireUnstableProvider(app, authority))
            assertNull(authority, resolver.acquireExistingProvider(app, authority))
        }
        assertTrue(platform.asked.toString(), platform.asked.isEmpty())
        // An installed package's authority still reaches the platform.
        assertTrue(resolver.acquireProvider(app, OTHER_AUTHORITY) != null)
        assertEquals(listOf(OTHER_AUTHORITY), platform.asked)
    }

    /**
     * A platform resolver that has every provider: it answers each lookup the
     * guest's resolver passes on, and remembers the authority.
     */
    private class RecordingResolver(context: Context) : android.content.ContentResolver(context) {
        val asked = mutableListOf<String>()
        private val provider = java.lang.reflect.Proxy.newProxyInstance(
            javaClass.classLoader,
            arrayOf(android.content.IContentProvider::class.java),
        ) { _, _, _ -> null } as android.content.IContentProvider

        fun acquireProvider(context: Context, name: String): android.content.IContentProvider {
            asked += name
            return provider
        }

        fun acquireExistingProvider(context: Context, name: String): android.content.IContentProvider {
            asked += name
            return provider
        }

        fun acquireUnstableProvider(context: Context, name: String): android.content.IContentProvider {
            asked += name
            return provider
        }

        fun releaseProvider(provider: android.content.IContentProvider): Boolean = true

        fun releaseUnstableProvider(provider: android.content.IContentProvider): Boolean = true

        fun unstableProviderDied(provider: android.content.IContentProvider) = Unit
    }

    private fun guestContext(): GuestLauncher.GuestContext =
        GuestLauncher.GuestContext(
            app,
            app.resources,
            javaClass.classLoader!!,
            "/nonexistent.apk",
            null,
            null,
            app.getSystemService(android.hardware.display.DisplayManager::class.java)
                .getDisplay(android.view.Display.DEFAULT_DISPLAY),
            GUEST,
            startGuest = { false },
            services = GuestServices({ null }, { _, _, _ -> error("no services") }),
            slots = GuestSlots(
                app,
                "/nonexistent.apk",
                GUEST,
                GuestServiceProcesses.read(app, "/nonexistent.apk"),
                ownProcess = null,
            ),
            guestResourcesFor = { null },
        )

    private companion object {
        const val VENDING = "com.android.vending"
        const val GMS = "com.google.android.gms"
        const val GSF = "com.google.android.gsf"
        val ABSENT = listOf(VENDING, GMS, GSF, "com.google.android.gsf.login")
        const val GUEST = "com.example.guest"
        const val BILLING_ACTION = "com.android.vending.billing.InAppBillingService.BIND"
        const val BILLING_SERVICE = "com.google.android.finsky.billing.iab.InAppBillingService"
        const val STORE_ACTIVITY = "com.google.android.finsky.activities.MainActivity"
        const val TOKEN_ACTION = "com.google.android.c2dm.intent.REGISTER"
        const val TOKEN_RECEIVER = "com.google.android.gms.gcm.GcmReceiver"
        const val GSERVICES = "com.google.android.gsf.gservices"
        const val PHENOTYPE = "com.google.android.gms.phenotype"
        const val OTHER = "com.example.other"
        const val OTHER_AUTHORITY = "com.example.other.provider"
    }
}
