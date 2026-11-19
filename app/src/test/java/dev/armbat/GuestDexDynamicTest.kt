// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.android.tools.smali.dexlib2.AccessFlags
import com.android.tools.smali.dexlib2.DexFileFactory
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.Opcodes
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.iface.reference.TypeReference
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef
import com.android.tools.smali.dexlib2.immutable.ImmutableDexFile
import com.android.tools.smali.dexlib2.immutable.ImmutableMethod
import com.android.tools.smali.dexlib2.immutable.ImmutableMethodImplementation
import com.android.tools.smali.dexlib2.immutable.ImmutableMethodParameter
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction10x
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction11x
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction21c
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableTypeReference
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * A dex the guest loads at run time gets the launch-time rewrite too.
 * Facebook Audience Network loads assets/audience_network.dex through
 * InMemoryDexClassLoader; its PendingIntent.getActivity without a mutability
 * flag reached the framework as the container's (target 36) and threw in
 * My Talking Tom.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestDexDynamicTest {
    private companion object {
        const val IN_MEMORY = "Ldalvik/system/InMemoryDexClassLoader;"

        fun pendingIntentCall() = arrayOf<com.android.tools.smali.dexlib2.iface.instruction.Instruction>(
            ImmutableInstruction35c(
                Opcode.INVOKE_STATIC, 4, 0, 1, 2, 3, 0,
                ImmutableMethodReference(
                    "Landroid/app/PendingIntent;",
                    "getActivity",
                    listOf("Landroid/content/Context;", "I", "Landroid/content/Intent;", "I"),
                    "Landroid/app/PendingIntent;",
                ),
            ),
        )
    }

    private val context = RuntimeEnvironment.getApplication()
    private lateinit var root: File

    @Before
    fun setUp() {
        root = File(context.cacheDir, "dynamic-test").apply {
            deleteRecursively()
            mkdirs()
        }
        GuestDex.attachDynamic(
            context,
            "com.example.guest",
            File(context.cacheDir, "data"),
            File(context.cacheDir, "obb"),
        )
    }

    @Test
    fun pendingIntentInLoadedDexGoesToGuestPendingIntents() {
        val dex = writeDex("a.dex", *pendingIntentCall())

        val patch = GuestDex.rewriteDynamic(dex)

        assertNotNull(patch)
        assertEquals(listOf("Ldev/armbat/GuestPendingIntents;"), calledClasses(patch!!))
        // The next load of the same dex reuses the patch.
        assertEquals(patch, GuestDex.rewriteDynamic(dex))
    }

    /** Picsart loads assets/ads_dex.jar through DexClassLoader: the dex inside a jar is rewritten too. */
    @Test
    fun jarOnDexClassLoaderPathGetsPatchFirst() {
        GuestDexRuntime.initialize(context)
        val dex = writeDex("e.dex", *pendingIntentCall())
        val jar = File(root, "ads_dex.jar")
        ZipOutputStream(jar.outputStream()).use { zip ->
            zip.putNextEntry(ZipEntry("classes.dex"))
            zip.write(dex.readBytes())
            zip.closeEntry()
        }

        val path = GuestDexRuntime.stageDexPath(jar.absolutePath).split(File.pathSeparatorChar)

        assertEquals(2, path.size)
        assertEquals(listOf("Ldev/armbat/GuestPendingIntents;"), calledClasses(File(path[0])))
        assertTrue(path[1].endsWith(".jar"))
    }

    @Test
    fun inMemoryLoaderInLoadedDexBecomesGuestLoader() {
        val dex = writeDex("b.dex", *newInMemoryLoader(), returnType = "Ljava/lang/ClassLoader;")

        val patch = GuestDex.rewriteDynamic(dex)!!
        val method = DexFileFactory.loadDexFile(patch, Opcodes.getDefault()).classes.single().methods.single()
        val instructions = method.implementation!!.instructions.toList()

        assertEquals(
            "Ldev/armbat/GuestInMemoryDexClassLoader;",
            ((instructions[0] as ReferenceInstruction).reference as TypeReference).type,
        )
        assertEquals(
            "Ldev/armbat/GuestInMemoryDexClassLoader;",
            ((instructions[1] as ReferenceInstruction).reference as MethodReference).definingClass,
        )
    }

    /**
     * InMemoryDexClassLoader is final, so the substitute is a DexClassLoader:
     * code that returns or passes the platform type has to keep it, or ART's
     * verifier rejects the whole class.
     */
    @Test
    fun inMemoryLoaderTypedAsPlatformClassIsKept() {
        val dex = writeDex("d.dex", *newInMemoryLoader(), returnType = IN_MEMORY)

        val patch = GuestDex.rewriteDynamic(dex)

        assertTrue(patch == null || "Ldev/armbat/GuestInMemoryDexClassLoader;" !in calledClasses(patch))
    }

    @Test
    fun dexWithoutRedirectsHasNoPatch() {
        val dex = writeDex(
            "c.dex",
            ImmutableInstruction35c(
                Opcode.INVOKE_STATIC, 0, 0, 0, 0, 0, 0,
                ImmutableMethodReference("Lcom/example/Other;", "run", emptyList(), "V"),
            ),
        )

        assertNull(GuestDex.rewriteDynamic(dex))
    }

    /** One class, one static method `(Context, int, Intent, int)`: the given body, then a return. */
    private fun writeDex(
        name: String,
        vararg body: com.android.tools.smali.dexlib2.iface.instruction.Instruction,
        returnType: String = "V",
    ): File {
        val end = if (returnType == "V") {
            ImmutableInstruction10x(Opcode.RETURN_VOID)
        } else {
            ImmutableInstruction11x(Opcode.RETURN_OBJECT, 0)
        }
        val method = ImmutableMethod(
            "Lcom/example/Sdk;",
            "call",
            listOf(
                ImmutableMethodParameter("Landroid/content/Context;", null, null),
                ImmutableMethodParameter("I", null, null),
                ImmutableMethodParameter("Landroid/content/Intent;", null, null),
                ImmutableMethodParameter("I", null, null),
            ),
            returnType,
            AccessFlags.PUBLIC.value or AccessFlags.STATIC.value,
            null,
            null,
            ImmutableMethodImplementation(4, body.toList() + end, null, null),
        )
        val type = ImmutableClassDef(
            "Lcom/example/Sdk;",
            AccessFlags.PUBLIC.value,
            "Ljava/lang/Object;",
            null,
            null,
            null,
            null,
            listOf(method),
        )
        val file = File(root, name)
        DexFileFactory.writeDexFile(file.absolutePath, ImmutableDexFile(Opcodes.getDefault(), listOf(type)))
        return file
    }

    private fun newInMemoryLoader() = arrayOf<com.android.tools.smali.dexlib2.iface.instruction.Instruction>(
        ImmutableInstruction21c(Opcode.NEW_INSTANCE, 0, ImmutableTypeReference(IN_MEMORY)),
        ImmutableInstruction35c(
            Opcode.INVOKE_DIRECT, 3, 0, 1, 2, 0, 0,
            ImmutableMethodReference(
                IN_MEMORY,
                "<init>",
                listOf("Ljava/nio/ByteBuffer;", "Ljava/lang/ClassLoader;"),
                "V",
            ),
        ),
    )

    private fun calledClasses(dex: File): List<String> =
        DexFileFactory.loadDexFile(dex, Opcodes.getDefault()).classes.flatMap { type ->
            type.methods.flatMap { method ->
                method.implementation!!.instructions.mapNotNull {
                    ((it as? ReferenceInstruction)?.reference as? MethodReference)?.definingClass
                }
            }
        }
}
