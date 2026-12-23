// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ComponentName
import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.pm.ApplicationInfo
import android.content.pm.ComponentInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.PackageManager.ComponentInfoFlags
import android.content.pm.PackageManager.NameNotFoundException
import android.content.pm.PackageManager.ResolveInfoFlags
import android.content.pm.ProviderInfo
import android.content.pm.ServiceInfo
import android.content.pm.VersionedPackage
import android.os.Bundle
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import kotlin.random.Random

/** The package manager's answers agree whatever way they are asked, for the archive's own package and for the Play packages it must not see. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [33])
class GuestPackageManagerPropertyTest {
    private val app = RuntimeEnvironment.getApplication()
    private var turn = 0

    @Before
    fun setUp() {
        shadowOf(app.packageManager).installPackage(PackageInfo().apply {
            packageName = HOST
            applicationInfo = ApplicationInfo().apply {
                packageName = HOST
                name = "dev.armbat.ArmbatApp"
                uid = 10123
                flags = ApplicationInfo.FLAG_DEBUGGABLE or ApplicationInfo.FLAG_INSTALLED
            }
        })
        shadowOf(app.packageManager).setPackagesForUid(10123, HOST)
    }

    /** One made-up archive and its manager. */
    private inner class Archive(random: Random) {
        private val path = "/games/archive${turn++ % 4}.apk"
        val application = ApplicationInfo().apply {
            packageName = ARCHIVE
            targetSdkVersion = random.nextInt(14, 35)
            labelRes = random.nextInt(1, 1000)
            nonLocalizedLabel = "Game ${random.nextInt(100)}"
            name = "$ARCHIVE.App"
            className = name
            theme = random.nextInt()
            flags = random.nextInt()
        }

        private fun <T : ComponentInfo> fill(info: T, kind: String, number: Int, random: Random): T = info.apply {
            packageName = ARCHIVE
            name = "$ARCHIVE.$kind$number"
            processName = listOf(null, ARCHIVE, "$ARCHIVE:other").random(random)
            // The parser gives an applicationInfo of its own, without a uid or a data folder.
            if (random.nextBoolean()) applicationInfo = ApplicationInfo(application)
            if (random.nextBoolean()) metaData = Bundle().apply { putInt("n", number) }
        }

        val activities = List(random.nextInt(4)) { fill(ActivityInfo(), "Activity", it, random) }
        val receivers = List(random.nextInt(4)) { fill(ActivityInfo(), "Receiver", it, random) }
        val services = List(random.nextInt(4)) { fill(ServiceInfo(), "Service", it, random) }
        val providers = List(random.nextInt(4)) { number ->
            fill(ProviderInfo(), "Provider", number, random).apply { authority = "$ARCHIVE.p$number;$ARCHIVE.q$number" }
        }
        val manager: GuestPackageManager

        init {
            shadowOf(app.packageManager).setPackageArchiveInfo(path, PackageInfo().also {
                it.packageName = ARCHIVE
                it.applicationInfo = application
                it.activities = activities.toTypedArray()
                it.receivers = receivers.toTypedArray()
                it.services = services.toTypedArray()
                it.providers = providers.toTypedArray()
            })
            manager = GuestPackageManager(app.packageManager, application, path, null, HOST)
        }
    }

    private fun meta(random: Random) = if (random.nextBoolean()) PackageManager.GET_META_DATA else 0

    private fun missing(ask: () -> Any?): Boolean = try {
        ask()
        false
    } catch (missing: NameNotFoundException) {
        true
    }

    /** An activity, service or provider of the manifest is found by name, by an explicit query and by either kind of flags, and nothing else is. */
    @Test
    fun declaredComponentsAreFoundEveryWay() = forAll(500) { random ->
        val archive = Archive(random)
        val manager = archive.manager
        val flags = meta(random)
        val wide = ComponentInfoFlags.of(flags.toLong())
        val query = ResolveInfoFlags.of(flags.toLong())
        fun same(declared: ComponentInfo, found: ComponentInfo?, way: String) {
            assertNotNull("$way ${declared.name}", found)
            assertEquals(way, declared.name, found!!.name)
            assertEquals(way, ARCHIVE, found.packageName)
            assertEquals(way, ARCHIVE, found.applicationInfo.packageName)
            assertEquals(way, declared.processName ?: ARCHIVE, found.processName ?: ARCHIVE)
            if (flags != 0) assertEquals("$way meta-data", declared.metaData?.getInt("n"), found.metaData?.getInt("n"))
        }
        for (activity in archive.activities) {
            val component = ComponentName(ARCHIVE, activity.name)
            val intent = Intent().setComponent(component)
            same(activity, manager.getActivityInfo(component, flags), "getActivityInfo")
            same(activity, manager.getActivityInfo(component, wide), "getActivityInfo, wide flags")
            same(activity, manager.queryIntentActivities(intent, flags).single().activityInfo, "queryIntentActivities")
            same(activity, manager.queryIntentActivities(intent, query).single().activityInfo, "queryIntentActivities, wide flags")
            same(activity, manager.resolveActivity(intent, flags)?.activityInfo, "resolveActivity")
            same(activity, manager.resolveActivity(intent, query)?.activityInfo, "resolveActivity, wide flags")
        }
        for (service in archive.services) {
            val component = ComponentName(ARCHIVE, service.name)
            val found = manager.getServiceInfo(component, flags)
            same(service, found, "getServiceInfo")
            assertNotNull("GeckoView compares it with its own", found.processName)
            same(service, manager.getServiceInfo(component, wide), "getServiceInfo, wide flags")
            same(service, manager.queryIntentServices(Intent().setComponent(component), flags).single().serviceInfo, "queryIntentServices")
        }
        for (provider in archive.providers) {
            val component = ComponentName(ARCHIVE, provider.name)
            same(provider, manager.getProviderInfo(component, flags), "getProviderInfo")
            same(provider, manager.getProviderInfo(component, wide), "getProviderInfo, wide flags")
            for (authority in provider.authority.split(";")) {
                same(provider, manager.resolveContentProvider(authority, flags), "resolveContentProvider")
                same(provider, manager.resolveContentProvider(authority, wide), "resolveContentProvider, wide flags")
            }
        }
        val nobody = ComponentName(ARCHIVE, "$ARCHIVE.Nobody")
        assertTrue(missing { manager.getActivityInfo(nobody, flags) })
        assertTrue(missing { manager.getServiceInfo(nobody, flags) })
        assertTrue(missing { manager.getProviderInfo(nobody, flags) })
        assertEquals(null, manager.resolveContentProvider("$ARCHIVE.nobody", flags))
    }

    /** The archive's own package: who am I, by name, by uid and by version. */
    @Test
    fun theArchiveIsOneInstalledPackage() = forAll(500) { random ->
        val archive = Archive(random)
        val manager = archive.manager
        val flags = meta(random)
        val info = manager.getApplicationInfo(ARCHIVE, flags)
        assertEquals(ARCHIVE, info.packageName)
        assertEquals(10123, info.uid)
        assertEquals(archive.application.targetSdkVersion, info.targetSdkVersion)
        assertEquals(archive.application.name, info.name)
        assertEquals(archive.application.labelRes, info.labelRes)
        assertEquals(archive.application.theme, info.theme)
        // What the manifest says comes from the archive, what the phone knows from the container.
        val installed = app.packageManager.getApplicationInfo(HOST, 0).flags
        for (bit in 0 until 32) {
            val from = if ((MANIFEST ushr bit) and 1 != 0) archive.application.flags else installed
            assertEquals("flag $bit", (from ushr bit) and 1, (info.flags ushr bit) and 1)
        }
        assertEquals(info.uid, manager.getPackageUid(ARCHIVE, flags))
        assertEquals(info.uid, manager.getPackageUid(ARCHIVE, PackageManager.PackageInfoFlags.of(0)))
        assertEquals(listOf(ARCHIVE), manager.getPackagesForUid(info.uid)!!.toList())
        assertEquals(info.targetSdkVersion, manager.getTargetSdkVersion(ARCHIVE))
        for (found in listOf(
            manager.getPackageInfo(ARCHIVE, flags),
            manager.getPackageInfo(VersionedPackage(ARCHIVE, 1), flags),
            manager.getPackageInfo(ARCHIVE, PackageManager.PackageInfoFlags.of(flags.toLong())),
        )) {
            assertEquals(ARCHIVE, found.packageName)
            assertEquals(info.uid, found.applicationInfo!!.uid)
            assertEquals(info.targetSdkVersion, found.applicationInfo!!.targetSdkVersion)
        }
        assertEquals(PackageManager.COMPONENT_ENABLED_STATE_DEFAULT, manager.getApplicationEnabledSetting(ARCHIVE))
        assertEquals(null, manager.getInstallerPackageName(ARCHIVE))
        // What the archive sets on its own components it reads back.
        val states = HashMap<String, Int>()
        repeat(random.nextInt(6)) {
            val name = "$ARCHIVE.C${random.nextInt(3)}"
            val state = random.nextInt(3)
            manager.setComponentEnabledSetting(ComponentName(ARCHIVE, name), state, PackageManager.DONT_KILL_APP)
            states[name] = state
        }
        for (name in List(3) { "$ARCHIVE.C$it" }) {
            assertEquals(states[name] ?: 0, manager.getComponentEnabledSetting(ComponentName(ARCHIVE, name)))
        }
    }

    /**
     * A phone without Google services: a Play package answers every question
     * exactly as a name nobody ever installed does, although it is installed here.
     */
    @Test
    fun aHiddenPackageAnswersLikeOneThatNeverWas() {
        for (name in PLAY + OTHER) {
            shadowOf(app.packageManager).installPackage(PackageInfo().apply {
                packageName = name
                applicationInfo = ApplicationInfo().apply {
                    packageName = name
                    uid = 10200
                }
                activities = arrayOf(ActivityInfo().apply { packageName = name; this.name = "$name.A"; applicationInfo = ApplicationInfo().also { it.packageName = name } })
                services = arrayOf(ServiceInfo().apply { packageName = name; this.name = "$name.S"; applicationInfo = ApplicationInfo().also { it.packageName = name } })
            })
        }
        val questions = questions()
        val manager = Archive(Random(1)).manager
        // The questions tell an installed package from a missing one, else the comparison says nothing.
        val telling = questions.filter { (_, ask) -> outcome(manager, OTHER, ask) != outcome(manager, "com.never.installed", ask) }
        assertTrue("questions that see an installed package: ${telling.map { it.first }}", telling.size >= 10)
        forAll(100) { random ->
            val never = "com.never" + random.nextInt(1000)
            val hidden = PLAY.random(random)
            val told = questions.filter { (_, ask) -> outcome(manager, never, ask) != outcome(manager, hidden, ask) }
            assertEquals("$hidden", emptyList<String>(), told.map { (what, ask) -> "$what: ${outcome(manager, hidden, ask)}" })
        }
        assertTrue(manager.getInstalledPackages(0).none { it.packageName in PLAY })
        assertTrue(manager.getInstalledApplications(0).none { it.packageName in PLAY })
        assertTrue(manager.getInstalledPackages(0).any { it.packageName == OTHER })
    }

    private fun outcome(manager: PackageManager, name: String, ask: (PackageManager, String) -> Any?): String = try {
        when (val answer = ask(manager, name)) {
            null -> "null"
            is Collection<*> -> "${answer.size} found"
            is Number, is Boolean -> "$answer"
            else -> "found"
        }
    } catch (error: Exception) {
        error.javaClass.simpleName
    }

    private fun questions(): List<Pair<String, (PackageManager, String) -> Any?>> {
        val none = PackageManager.PackageInfoFlags.of(0)
        return listOf(
            "getPackageInfo" to { m, n -> m.getPackageInfo(n, 0) },
            "getPackageInfo wide" to { m, n -> m.getPackageInfo(n, none) },
            "getApplicationInfo" to { m, n -> m.getApplicationInfo(n, 0) },
            "getApplicationInfo wide" to { m, n -> m.getApplicationInfo(n, PackageManager.ApplicationInfoFlags.of(0)) },
            "getPackageUid" to { m, n -> m.getPackageUid(n, 0) },
            "getApplicationEnabledSetting" to { m, n -> m.getApplicationEnabledSetting(n) },
            "getApplicationIcon" to { m, n -> m.getApplicationIcon(n) },
            "getResourcesForApplication" to { m, n -> m.getResourcesForApplication(n) },
            "getLaunchIntentForPackage" to { m, n -> m.getLaunchIntentForPackage(n) },
            "getInstallSourceInfo" to { m, n -> m.getInstallSourceInfo(n) },
            "getActivityInfo" to { m, n -> m.getActivityInfo(ComponentName(n, "$n.A"), 0) },
            "getServiceInfo" to { m, n -> m.getServiceInfo(ComponentName(n, "$n.S"), 0) },
            "queryIntentActivities" to { m, n -> m.queryIntentActivities(Intent().setClassName(n, "$n.A"), 0) },
            "resolveActivity" to { m, n -> m.resolveActivity(Intent().setClassName(n, "$n.A"), 0) },
            "queryIntentServices" to { m, n -> m.queryIntentServices(Intent().setClassName(n, "$n.S"), 0) },
            "resolveService" to { m, n -> m.resolveService(Intent().setClassName(n, "$n.S"), 0) },
            "checkPermission" to { m, n -> m.checkPermission(android.Manifest.permission.INTERNET, n) },
            "checkSignatures" to { m, n -> m.checkSignatures(n, OTHER) },
        )
    }

    /** resolveService finds the service queryIntentServices finds. */
    @Test
    fun resolveServiceAgreesWithTheQuery() = forAll(300) { random ->
        val archive = Archive(random)
        for (service in archive.services) {
            val intent = Intent().setComponent(ComponentName(ARCHIVE, service.name))
            val query = archive.manager.queryIntentServices(intent, 0).single().serviceInfo.name
            assertEquals(query, archive.manager.resolveService(intent, 0)?.serviceInfo?.name)
        }
    }

    /** A receiver getPackageInfo lists can be asked for by name. */
    @Test
    fun declaredReceiversAreFoundEveryWay() = forAll(300) { random ->
        val archive = Archive(random)
        for (receiver in archive.receivers) {
            val component = ComponentName(ARCHIVE, receiver.name)
            val found = archive.manager.getReceiverInfo(component, PackageManager.GET_META_DATA)
            assertEquals(receiver.name, found.name)
            assertEquals(ARCHIVE, found.applicationInfo.packageName)
            assertEquals(receiver.metaData?.getInt("n"), found.metaData?.getInt("n"))
            assertEquals(null, archive.manager.getReceiverInfo(component, 0).metaData)
            assertEquals(receiver.name, archive.manager.queryBroadcastReceivers(Intent().setComponent(component), 0).single().activityInfo.name)
        }
        assertTrue(missing { archive.manager.getReceiverInfo(ComponentName(ARCHIVE, "$ARCHIVE.Nobody"), 0) })
    }

    /** The archive's own icon, logo, banner, resources and groups are there for its name, as for any installed package. */
    @Test
    fun theArchivesNameWorksForPicturesAndResources() = forAll(100) { random ->
        val manager = Archive(random).manager
        val asks = listOf<Pair<String, () -> Any?>>(
            "getApplicationIcon" to { manager.getApplicationIcon(ARCHIVE) },
            "getApplicationLogo" to { manager.getApplicationLogo(ARCHIVE) },
            "getApplicationBanner" to { manager.getApplicationBanner(ARCHIVE) },
            "getPackageGids" to { manager.getPackageGids(ARCHIVE) },
        )
        val (what, ask) = asks.random(random)
        assertTrue("$what(own package) answers", !missing(ask))
    }

    /** An app is in the list of installed apps it reads. */
    @Test
    fun theArchiveIsInTheListsOfInstalledPackages() = forAll(20) { random ->
        val manager = Archive(random).manager
        val packages = manager.getInstalledPackages(0)
        assertEquals(1, packages.count { it.packageName == ARCHIVE })
        assertEquals(1, manager.getInstalledApplications(0).count { it.packageName == ARCHIVE })
        assertTrue("the container is not a package of the archive's phone", packages.none { it.packageName == HOST })
    }

    /** The application a component names is the one the package manager names. */
    @Test
    fun aComponentNamesTheSameApplication() = forAll(300) { random ->
        val archive = Archive(random)
        val manager = archive.manager
        val info = manager.getApplicationInfo(ARCHIVE, 0)
        val found = archive.activities.map { manager.getActivityInfo(ComponentName(ARCHIVE, it.name), 0) } +
            archive.services.map { manager.getServiceInfo(ComponentName(ARCHIVE, it.name), 0) } +
            archive.providers.map { manager.getProviderInfo(ComponentName(ARCHIVE, it.name), 0) }
        for (component in found) {
            assertEquals("${component.name} uid", info.uid, component.applicationInfo.uid)
            assertEquals("${component.name} data folder", info.dataDir, component.applicationInfo.dataDir)
            assertEquals("${component.name} meta-data without the flag", null, component.metaData)
        }
    }

    private companion object {
        const val ARCHIVE = "com.example.game"
        const val HOST = "dev.armbat.host"
        const val OTHER = "com.example.other"
        val PLAY = listOf("com.android.vending", "com.google.android.gms", "com.google.android.gsf", "com.google.android.gsf.login")

        /** The ApplicationInfo flags Android's manifest reference sets from an attribute of the application element. */
        const val MANIFEST = ApplicationInfo.FLAG_DEBUGGABLE or ApplicationInfo.FLAG_TEST_ONLY or ApplicationInfo.FLAG_HAS_CODE or
            ApplicationInfo.FLAG_ALLOW_TASK_REPARENTING or ApplicationInfo.FLAG_ALLOW_CLEAR_USER_DATA or
            ApplicationInfo.FLAG_ALLOW_BACKUP or ApplicationInfo.FLAG_KILL_AFTER_RESTORE or
            ApplicationInfo.FLAG_RESTORE_ANY_VERSION or ApplicationInfo.FLAG_FULL_BACKUP_ONLY or ApplicationInfo.FLAG_LARGE_HEAP or
            ApplicationInfo.FLAG_VM_SAFE_MODE or ApplicationInfo.FLAG_SUPPORTS_RTL or
            ApplicationInfo.FLAG_USES_CLEARTEXT_TRAFFIC or ApplicationInfo.FLAG_EXTRACT_NATIVE_LIBS
    }
}
