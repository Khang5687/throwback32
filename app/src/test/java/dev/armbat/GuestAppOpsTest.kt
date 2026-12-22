// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.AttributionSource
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.lang.reflect.Method
import java.lang.reflect.Proxy

/**
 * The app-op service answers "errored" for a package that is not installed
 * under the caller's uid, and PermissionChecker reads that as a denied
 * permission: ES File Explorer never left its storage question. The guest's
 * service is asked as the container, and the storage ops follow the
 * permission the archive was given.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestAppOpsTest {
    private val type = Class.forName("com.android.internal.app.IAppOpsService")
    private val noted = Class.forName("android.app.SyncNotedAppOp")
    private val names = mutableListOf<String?>()
    private var mode = IGNORED

    // The platform's service: errored for any name but the container's.
    private val platform = Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, method, args ->
        val name = args.firstNotNullOfOrNull { (it as? AttributionSource)?.next?.packageName ?: it as? String }
        names += name
        val answer = if (name == BuildConfig.APPLICATION_ID) mode else ERRORED
        if (method.returnType == noted) noted(answer) else answer
    }

    private fun noted(mode: Int): Any {
        val constructor = noted.declaredConstructors.first { it.parameterTypes.firstOrNull() == Integer.TYPE }
        constructor.isAccessible = true
        val rest = constructor.parameterTypes.drop(1).map { if (it == Integer.TYPE) 0 else null }
        return constructor.newInstance(mode, *rest.toTypedArray())
    }

    private var granted = true
    private val service = GuestAppOps.wrap(type, platform, GUEST) { granted }

    private fun method(name: String): Method = type.methods.first { it.name == name }

    private fun check(op: Int, name: String): Any? = method("checkOperation").invoke(service, op, 10411, name)

    /** noteProxyOpNoThrow's call: the archive's context notes an op for the archive. */
    private fun noteProxy(op: Int): Int {
        val source = AttributionSource.Builder(10411).setPackageName(GUEST)
            .setNext(AttributionSource.Builder(10411).setPackageName(GUEST).build())
            .build()
        val note = method("noteProxyOperation")
        var ints = 0
        val args = note.parameterTypes.map {
            when (it) {
                Integer.TYPE -> if (ints++ == 0) op else 0
                AttributionSource::class.java -> source
                java.lang.Boolean.TYPE -> false
                else -> null
            }
        }
        val answer = note.invoke(service, *args.toTypedArray())
        return noted.getMethod("getOpMode").invoke(answer) as Int
    }

    @Test
    fun archiveIsAskedAboutAsTheContainer() {
        assertEquals(IGNORED, check(CAMERA, GUEST))
        assertEquals(IGNORED, noteProxy(CAMERA))
        assertEquals(listOf(BuildConfig.APPLICATION_ID, BuildConfig.APPLICATION_ID), names)
    }

    @Test
    fun storageOpsFollowTheGrantedPermission() {
        assertEquals(ALLOWED, check(READ_STORAGE, GUEST))
        assertEquals(ALLOWED, noteProxy(READ_STORAGE))

        granted = false
        assertEquals(IGNORED, check(READ_STORAGE, GUEST))
        assertEquals(IGNORED, noteProxy(READ_STORAGE))
    }

    @Test
    fun otherPackagesKeepThePlatformsAnswer() {
        assertEquals(ERRORED, check(READ_STORAGE, "com.example.other"))
        assertEquals(listOf("com.example.other"), names)
    }

    private companion object {
        const val GUEST = "com.estrongs.android.pop"
        const val ALLOWED = 0
        const val IGNORED = 1
        const val ERRORED = 2
        const val CAMERA = 26
        const val READ_STORAGE = 59
    }
}
