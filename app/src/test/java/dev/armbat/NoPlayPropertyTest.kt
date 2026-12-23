// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.ProviderInfo
import android.os.Process
import android.os.UserHandle
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
import java.lang.reflect.Modifier
import java.lang.reflect.Proxy
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * A phone without Google Play (e541caa, 8b252a4), where the real phone has it: whatever a guest asks about a Play package
 * is answered as for a package nobody ever installed, and no list names one. The questions are all the methods the
 * platform's PackageManager and Context declare, so one we forgot is asked too.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class NoPlayPropertyTest {
    private lateinit var app: Application

    @Before
    fun installPlay() {
        app = RuntimeEnvironment.getApplication()
        val shadow = shadowOf(app.packageManager)
        for ((index, name) in (PLAY + OTHER).withIndex()) {
            shadow.installPackage(PackageInfo().also { info ->
                info.packageName = name
                info.versionCode = 7
                info.applicationInfo = ApplicationInfo().also {
                    it.packageName = name
                    it.uid = UID + index
                    it.enabled = true
                    it.targetSdkVersion = 33
                }
                info.providers = arrayOf(ProviderInfo().also {
                    it.packageName = name
                    it.name = "$name.Part"
                    it.authority = "$name.provider"
                    it.enabled = true
                    it.exported = true
                    it.applicationInfo = info.applicationInfo
                })
            })
            shadow.setPackagesForUid(UID + index, name)
            shadow.setNameForUid(UID + index, name)
            val part = ComponentName(name, "$name.Part")
            val filter = IntentFilter(ACTION).apply { addCategory(Intent.CATEGORY_DEFAULT) }
            shadow.addServiceIfNotPresent(part)
            shadow.addIntentFilterForService(part, filter)
            shadow.addReceiverIfNotPresent(part)
            shadow.addIntentFilterForReceiver(part, filter)
            shadow.addActivityIfNotPresent(part)
            shadow.addIntentFilterForActivity(part, filter)
        }
    }

    /** An argument for [type]; every text, component and intent names [name], every uid is [uid]. */
    private fun argument(type: Class<*>, name: String, uid: Int, random: Random): Any? = when (type) {
        String::class.java, CharSequence::class.java -> name
        ComponentName::class.java -> ComponentName(name, "$name.Part")
        Intent::class.java -> Intent(ACTION).also {
            when (random.nextInt(3)) {
                0 -> it.setPackage(name)
                1 -> it.component = ComponentName(name, "$name.Part")
                else -> it.setPackage(name).component = ComponentName(name, "$name.Part")
            }
        }
        Int::class.javaPrimitiveType -> if (uid != 0) uid else 0
        Long::class.javaPrimitiveType -> 0L
        Boolean::class.javaPrimitiveType -> true
        Array<String>::class.java -> arrayOf(name)
        List::class.java, Collection::class.java -> listOf(name)
        Set::class.java -> setOf(name)
        ByteArray::class.java -> ByteArray(4)
        // A guest that is told of no Play package has no description of one either.
        ApplicationInfo::class.java -> app.applicationInfo
        UserHandle::class.java -> Process.myUserHandle()
        PackageManager.ApplicationInfoFlags::class.java -> PackageManager.ApplicationInfoFlags.of(0)
        PackageManager.PackageInfoFlags::class.java -> PackageManager.PackageInfoFlags.of(0)
        PackageManager.ResolveInfoFlags::class.java -> PackageManager.ResolveInfoFlags.of(0)
        PackageManager.ComponentInfoFlags::class.java -> PackageManager.ComponentInfoFlags.of(0)
        else -> if (type.isInterface) Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, _, _ -> null } else null
    }

    private fun call(target: Any, method: Method, arguments: List<Any?>): String = try {
        said(method.invoke(target, *arguments.toTypedArray()), 0)
    } catch (thrown: InvocationTargetException) {
        "threw ${thrown.targetException.javaClass.name}"
    }

    /** An answer as text, with the packages it names. */
    private fun said(value: Any?, depth: Int): String = when {
        value == null -> "null"
        value is Array<*> -> value.map { said(it, depth) }.toString()
        value is IntArray -> value.toList().toString()
        value is Iterable<*> -> value.map { said(it, depth) }.toString()
        value is String || value is Number || value is Boolean || value is CharSequence -> value.toString()
        value.javaClass.name.startsWith("android.content") && depth < 3 && value !is Context && value !is PackageManager ->
            value.javaClass.simpleName + value.javaClass.fields.filter { !Modifier.isStatic(it.modifiers) }
                .joinToString(prefix = "{", postfix = "}") { "${it.name}=${said(it.get(value), depth + 1)}" } + (if (value is Intent) value.toString() else "")
        else -> value.javaClass.name
    }

    // e541caa, 8b252a4: every question, for the int and the text forms alike.
    @Test
    fun aPlayPackageIsAskedAboutAsOneNobodyInstalled() {
        val packages = GuestPackageManager(app.packageManager, null, "/nonexistent.apk", null, app.packageName, app.cacheDir)
        val methods = PackageManager::class.java.methods
            .filter { it.declaringClass == PackageManager::class.java && !Modifier.isStatic(it.modifiers) && !it.name.contains('$') }
            .filter { method -> CHANGES.none { method.name.startsWith(it) } && !method.name.endsWith("AsUser") }
            .sortedBy { it.toString() }
        var told = 0
        val leaks = sortedSetOf<String>()
        forAll(methods.size * 4) { random ->
            val method = methods.random(random)
            val uid = method.name.contains("Uid")
            val seed = random.nextInt()
            fun ask(manager: PackageManager, index: Int?): String {
                val name = index?.let { (PLAY + OTHER)[it] } ?: NOBODY
                val number = if (!uid) 0 else index?.let { UID + it } ?: (UID + 500)
                return call(manager, method, method.parameterTypes.map { argument(it, name, number, Random(seed)) }).replace(name, NOBODY)
            }
            val index = random.nextInt(PLAY.size)
            // Where the platform tells an installed package from none, the question is one that counts.
            if (ask(app.packageManager, PLAY.size) != ask(app.packageManager, null)) told++
            val answer = ask(packages, index)
            // Robolectric is milder about an unknown package than a device, so a refusal of ours is no leak.
            val nobody = ask(packages, null)
            val real = !nobody.startsWith("threw") || nobody.endsWith("NameNotFoundException") || nobody.endsWith("IllegalArgumentException")
            if (answer != nobody && real && !answer.startsWith("threw")) leaks += "${method.name}(${method.parameterTypes.joinToString { it.simpleName }})"
            if (PLAY.any { it in answer }) leaks += "${method.name} names one"
        }
        assertEquals("answers that give a Play package away", emptySet<String>(), leaks)
        if (System.getenv("TB32_PROP_SEEDS").isNullOrEmpty()) assertTrue("$told questions told them apart", told > 40)
    }

    // 8b252a4: a bind, start or broadcast for a Play package goes nowhere, through every overload of Context.
    @Test
    fun nothingAGuestSendsReachesAPlayPackage() {
        val context = guestContext()
        val methods = Context::class.java.methods
            .filter { method -> SENDS.any { method.name.startsWith(it) } && method.parameterTypes.contains(Intent::class.java) && "${method.name}/${method.parameterCount}" !in HIDDEN }
            .sortedBy { it.toString() }
        assertTrue("$methods", methods.size > 10)
        val shadow = shadowOf(app)
        val leaks = sortedSetOf<String>()
        var sent = 0
        forAll(methods.size * 8) { random ->
            val method = methods.random(random)
            val seed = random.nextInt()
            fun reached(name: String): Boolean {
                shadow.clearStartedServices()
                shadow.boundServiceConnections.clear()
                val before = shadow.broadcastIntents.size
                call(context, method, method.parameterTypes.map { argument(it, name, 0, Random(seed)) })
                return shadow.broadcastIntents.size > before || shadow.nextStartedService != null || shadow.boundServiceConnections.isNotEmpty()
            }
            if (reached(OTHER)) sent++
            if (reached(PLAY.random(random))) leaks += "${method.name}(${method.parameterTypes.joinToString { it.simpleName }})"
        }
        assertEquals("sent to a Play package", emptySet<String>(), leaks)
        if (System.getenv("TB32_PROP_SEEDS").isNullOrEmpty()) assertTrue("$sent reached an installed package", sent > 20)
    }

    // e541caa: Gservices and Phenotype settings, and any other authority of a Play package, are unknown.
    @Test
    fun aPlayProviderIsAnUnknownAuthority() = forAll(300) { random ->
        val asked = ArrayList<String>()
        val platform = object : android.content.ContentResolver(app) {
            private val provider = Proxy.newProxyInstance(javaClass.classLoader, arrayOf(android.content.IContentProvider::class.java)) { _, _, _ -> null } as android.content.IContentProvider

            @Suppress("unused") fun acquireProvider(context: Context, name: String) = provider.also { asked += name }
            @Suppress("unused") fun acquireExistingProvider(context: Context, name: String) = provider.also { asked += name }
            @Suppress("unused") fun acquireUnstableProvider(context: Context, name: String) = provider.also { asked += name }
            @Suppress("unused") fun releaseProvider(provider: android.content.IContentProvider) = true
            @Suppress("unused") fun releaseUnstableProvider(provider: android.content.IContentProvider) = true
            @Suppress("unused") fun unstableProviderDied(provider: android.content.IContentProvider) = Unit
        }
        val resolver = GuestContentResolver(app, platform)
        repeat(3) {
            val owner = (PLAY + OTHER + NOBODY).random(random)
            val authority = listOf("", "0@", "10@").random(random) + owner + ".provider"
            asked.clear()
            val found = when (random.nextInt(3)) {
                0 -> resolver.acquireProvider(app, authority)
                1 -> resolver.acquireUnstableProvider(app, authority)
                else -> resolver.acquireExistingProvider(app, authority)
            }
            assertEquals(authority, owner !in PLAY, found != null)
            assertEquals(authority, if (owner in PLAY) emptyList() else listOf(authority), asked)
        }
    }

    private fun guestContext() = GuestLauncher.GuestContext(
        app, app.resources, javaClass.classLoader!!, "/nonexistent.apk", null, null,
        app.getSystemService(android.hardware.display.DisplayManager::class.java).getDisplay(android.view.Display.DEFAULT_DISPLAY),
        "com.example.guest", startGuest = { false }, services = GuestServices({ null }, { _, _, _ -> error("no services") }),
        slots = GuestSlots(app, "/nonexistent.apk", "com.example.guest", GuestServiceProcesses.read(app, "/nonexistent.apk"), ownProcess = null),
        guestResourcesFor = { null },
    )

    private companion object {
        val PLAY = listOf("com.android.vending", "com.google.android.gms", "com.google.android.gsf", "com.google.android.gsf.login")
        const val OTHER = "com.example.other"
        const val NOBODY = "com.example.nobody"
        const val ACTION = "com.example.ACTION"
        const val UID = 10_200

        /** Methods that change the phone rather than ask about it. */
        val CHANGES = listOf("set", "add", "remove", "delete", "install", "clear", "replace", "grant", "revoke", "update", "extend", "flush", "free", "verify", "reset", "register", "unregister", "send", "make", "move", "relinquish", "request")

        /** Forms the SDK does not have, by their number of parameters. */
        val HIDDEN = setOf(
            "startServiceAsUser/2", "startForegroundServiceAsUser/2", "sendBroadcastAsUser/4", "sendBroadcastAsUser/5",
            "sendOrderedBroadcastAsUser/9", "sendOrderedBroadcastAsUser/10", "bindServiceAsUser/5", "sendBroadcast/4",
        )
        val SENDS = listOf("send", "bind", "startService", "startForegroundService")
    }
}
