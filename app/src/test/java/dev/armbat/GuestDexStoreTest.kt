// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.Signature
import android.net.Uri
import com.android.tools.smali.dexlib2.AccessFlags
import com.android.tools.smali.dexlib2.DexFileFactory
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.Opcodes
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.reference.StringReference
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef
import com.android.tools.smali.dexlib2.immutable.ImmutableDexFile
import com.android.tools.smali.dexlib2.immutable.ImmutableMethod
import com.android.tools.smali.dexlib2.immutable.ImmutableMethodImplementation
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction10x
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction21c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableStringReference
import java.io.File
import java.io.FileNotFoundException
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowBinder

/**
 * Two builds of the container installed side by side (app/build.gradle.kts,
 * tb32.buildTag) must not collide, and the second must not rewrite a guest's
 * code again: it takes the first one's rewrite and fills in its own paths.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestDexStoreTest {
    private companion object {
        const val GUEST = "com.example.guest"
        const val PEER = "dev.armbat.debug.peer"
        const val PEER_UID = 20001
        const val STRANGER = "com.example.stranger"
        const val STRANGER_UID = 20002
        val KEY = Signature("0a0b0c0d")
        val OTHER_KEY = Signature("01020304")
    }

    /** A peer build's store: the same provider, serving another folder. */
    class PeerProvider : GuestDexStoreProvider() {
        override fun storeRoot(context: Context): File = File(context.cacheDir, "peer-store")
    }

    private val context = RuntimeEnvironment.getApplication()

    @After
    fun tearDown() {
        ShadowBinder.reset()
    }

    /**
     * A tagged build is the same manifest under another applicationId; an
     * authority or a process named outside it would clash with the other
     * build at install time or share its process. Run under
     * -Ptb32.buildTag=<tag> this checks the tagged manifest.
     */
    @Test
    fun everyAuthorityAndProcessIsUnderTheApplicationId() {
        val own = context.packageName
        @Suppress("DEPRECATION")
        val info = context.packageManager.getPackageInfo(
            own,
            PackageManager.GET_PROVIDERS or PackageManager.GET_SERVICES or
                PackageManager.GET_RECEIVERS or PackageManager.GET_ACTIVITIES,
        )
        val providers = info.providers.orEmpty()
        assertTrue(providers.any { it.authority == "$own.dexstore" })
        for (provider in providers) {
            for (authority in provider.authority.split(';')) {
                assertTrue(authority, authority.startsWith("$own."))
            }
        }
        val components = providers.toList() + info.services.orEmpty() +
            info.receivers.orEmpty() + info.activities.orEmpty()
        assertTrue(components.any { it.processName == "$own:slot0" })
        for (component in components) {
            val process = component.processName ?: own
            assertTrue("${component.name} runs in $process", process == own || process.startsWith("$own:"))
        }
    }

    /**
     * The second install has other folders (another package, another tree)
     * and an empty launch cache, yet the stored rewrite serves it: one entry,
     * and its own paths in the patch, no stand-in left.
     */
    @Test
    fun secondInstallFillsItsOwnPathsIntoTheStoredRewrite() {
        val external = GuestStorage.root().absolutePath
        val shared = listOf("$external/Android/data/$GUEST/files/save", "$external/Download/x")
        val first = installPaths("first")
        GuestDex.attachDynamic(context, GUEST, first.data, first.obb)
        val firstPatch = GuestDex.rewriteDynamic(writeDex(first.staging))

        assertNotNull(firstPatch)
        assertEquals(
            listOf("${first.data.absolutePath}/files/save") + shared,
            strings(firstPatch!!),
        )

        val second = installPaths("second")
        GuestDex.attachDynamic(context, GUEST, second.data, second.obb)
        val secondPatch = GuestDex.rewriteDynamic(writeDex(second.staging))

        assertNotNull(secondPatch)
        assertEquals(
            listOf("${second.data.absolutePath}/files/save") + shared,
            strings(secondPatch!!),
        )
        assertEquals(1, storeEntries(GuestDexStore.root(context)).size)
    }

    @Test
    fun providerServesSameKeyCallerOnly() {
        trustPeers()
        val name = GuestDexStore.name(GUEST, "a".repeat(64))
        val bytes = byteArrayOf(1, 2, 3, 4)
        GuestDexStore.publish(context, name) { File(it, "patch-classes.dex").writeBytes(bytes) }
        val provider = Robolectric.buildContentProvider(GuestDexStoreProvider::class.java).create().get()
        fun uri(vararg path: String) = Uri.Builder().scheme("content").authority("x.dexstore")
            .apply { path.forEach { appendPath(it) } }.build()

        ShadowBinder.setCallingUid(PEER_UID)
        val served = provider.openFile(uri(name, "patch-classes.dex"), "r").use { descriptor ->
            java.io.FileInputStream(descriptor.fileDescriptor).readBytes()
        }
        assertArrayEquals(bytes, served)
        assertThrows(SecurityException::class.java) { provider.openFile(uri(name, "patch-classes.dex"), "rw") }
        assertThrows(FileNotFoundException::class.java) { provider.openFile(uri(name, ".."), "r") }
        assertThrows(FileNotFoundException::class.java) { provider.openFile(uri("..", ".ok"), "r") }
        assertThrows(FileNotFoundException::class.java) { provider.openFile(uri(name), "r") }
        assertThrows(FileNotFoundException::class.java) {
            provider.openFile(uri(name, "patch-classes.dex", "x"), "r")
        }

        ShadowBinder.setCallingUid(STRANGER_UID)
        assertThrows(SecurityException::class.java) { provider.openFile(uri(name, "patch-classes.dex"), "r") }
    }

    @Test
    fun missTakesAPeersEntryAndRefusesOneThatDoesNotMatchItsIndex() {
        trustPeers()
        Robolectric.buildContentProvider(PeerProvider::class.java).create("$PEER.dexstore")
        val peerRoot = File(context.cacheDir, "peer-store")
        val good = GuestDexStore.name(GUEST, "b".repeat(64))
        val bytes = byteArrayOf(9, 8, 7)
        File(peerRoot, good).apply {
            mkdirs()
            File(this, "patch-classes.dex").writeBytes(bytes)
            File(this, ".ok").writeText("patch-classes.dex ${GuestDexStore.sha256(File(this, "patch-classes.dex"))}\nend\n")
        }
        val bad = GuestDexStore.name(GUEST, "c".repeat(64))
        File(peerRoot, bad).apply {
            mkdirs()
            File(this, "patch-classes.dex").writeBytes(bytes)
            File(this, ".ok").writeText("patch-classes.dex ${"0".repeat(64)}\nend\n")
        }

        val found = GuestDexStore.find(context, good)

        assertNotNull(found)
        assertArrayEquals(bytes, found!!.single().readBytes())
        assertTrue(File(GuestDexStore.root(context), "$good/.ok").isFile)
        assertNull(GuestDexStore.find(context, bad))
        assertFalse(File(GuestDexStore.root(context), bad).exists())
    }

    @Test
    fun releaseAndDebugBuildsArePeersByNameAndLookalikesAreNot() {
        for (name in listOf("dev.throwback32", "dev.throwback32.debug", "dev.armbat", "dev.armbat.debug.b2")) {
            assertTrue(name, GuestDexStore.isContainer(name))
        }
        for (name in listOf("dev.throwback32x", "dev.armbatx", "dev", "com.example.dev.armbat")) {
            assertFalse(name, GuestDexStore.isContainer(name))
        }
    }

    /** This install and PEER share a key; STRANGER does not. */
    private fun trustPeers() {
        val manager = shadowOf(context.packageManager)
        @Suppress("DEPRECATION")
        manager.getInternalMutablePackageInfo(context.packageName).signatures = arrayOf(KEY)
        for ((name, uid, key) in listOf(Triple(PEER, PEER_UID, KEY), Triple(STRANGER, STRANGER_UID, OTHER_KEY))) {
            manager.installPackage(
                PackageInfo().apply {
                    packageName = name
                    applicationInfo = ApplicationInfo().apply {
                        packageName = name
                        this.uid = uid
                    }
                    @Suppress("DEPRECATION")
                    signatures = arrayOf(key)
                },
            )
            manager.setPackagesForUid(uid, name)
        }
    }

    private class InstallPaths(val data: File, val obb: File, val staging: File)

    private fun installPaths(name: String): InstallPaths {
        val base = File(context.cacheDir, name).apply {
            deleteRecursively()
            mkdirs()
        }
        return InstallPaths(File(base, "data"), File(base, "obb"), File(base, "staging").apply { mkdirs() })
    }

    private fun storeEntries(root: File): List<File> =
        root.listFiles { file -> file.isDirectory && !file.name.startsWith(".") }.orEmpty().toList()

    /** One class whose one method loads a private path, one of its external folder and one of the shared storage. */
    private fun writeDex(directory: File): File {
        val method = ImmutableMethod(
            "Lcom/example/Saves;",
            "paths",
            emptyList(),
            "V",
            AccessFlags.PUBLIC.value or AccessFlags.STATIC.value,
            null,
            null,
            ImmutableMethodImplementation(
                1,
                listOf(
                    ImmutableInstruction21c(
                        Opcode.CONST_STRING, 0, ImmutableStringReference("/data/data/$GUEST/files/save"),
                    ),
                    ImmutableInstruction21c(
                        Opcode.CONST_STRING, 0, ImmutableStringReference("/sdcard/Android/data/$GUEST/files/save"),
                    ),
                    ImmutableInstruction21c(Opcode.CONST_STRING, 0, ImmutableStringReference("/sdcard/Download/x")),
                    ImmutableInstruction10x(Opcode.RETURN_VOID),
                ),
                null,
                null,
            ),
        )
        val type = ImmutableClassDef(
            "Lcom/example/Saves;", AccessFlags.PUBLIC.value, "Ljava/lang/Object;",
            null, null, null, null, listOf(method),
        )
        val file = File(directory, "saves.dex")
        DexFileFactory.writeDexFile(file.absolutePath, ImmutableDexFile(Opcodes.getDefault(), listOf(type)))
        return file
    }

    private fun strings(dex: File): List<String> =
        DexFileFactory.loadDexFile(dex, Opcodes.getDefault()).classes.flatMap { type ->
            type.methods.flatMap { method ->
                method.implementation!!.instructions.mapNotNull {
                    ((it as? ReferenceInstruction)?.reference as? StringReference)?.string
                }
            }
        }
}
