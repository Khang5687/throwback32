// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.FiveRegisterInstruction
import com.android.tools.smali.dexlib2.iface.instruction.Instruction
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.instruction.RegisterRangeInstruction
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import java.io.File
import java.lang.reflect.Modifier
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * Every call GuestDex.redirect moves lands on a method that is there. The calls tried are all the methods the platform's
 * classes declare, so a new rule with a wrong helper, name or parameter fails without anyone listing it.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestDexRedirectPropertyTest {
    private val loader = javaClass.classLoader!!

    private fun descriptor(type: Class<*>): String = type.descriptorString()

    // Found from the first helper on: a missing overload is a NoSuchMethodError in the middle of a game.
    @Test
    fun aMovedCallLandsOnAMethodWithTheSameArguments() {
        val calls = OWNERS.flatMap { owner -> Class.forName(owner, false, loader).declaredMethods.filter { !it.isSynthetic && !it.name.contains('$') } }
        assertTrue("${calls.size}", calls.size > 500)
        val none = GuestDex.Lineage(emptyList())
        val moved = HashSet<String>()
        forAll(calls.size * 2) { random ->
            val method = calls.random(random)
            val static = Modifier.isStatic(method.modifiers)
            val owner = descriptor(method.declaringClass)
            val parameters = method.parameterTypes.map(::descriptor)
            val reference = ImmutableMethodReference(owner, method.name, parameters, descriptor(method.returnType))
            val words = parameters.sumOf { if (it == "J" || it == "D") 2L else 1L }.toInt() + if (static) 0 else 1
            val opcode = if (static) Opcode.INVOKE_STATIC else if (random.nextInt(3) == 0) Opcode.INVOKE_SUPER else Opcode.INVOKE_VIRTUAL
            val before = invoke(opcode, words, reference, random)
            val after = GuestDex.redirect(before, none) ?: return@forAll
            val target = (after as ReferenceInstruction).reference as MethodReference
            moved += "$owner->${method.name}"
            assertEquals(opcode == Opcode.INVOKE_SUPER, method.name == "onConsoleMessage" || target.name == "finishSuper")
            assertEquals(if (before is RegisterRangeInstruction) Opcode.INVOKE_STATIC_RANGE else Opcode.INVOKE_STATIC, after.opcode)
            assertEquals(registers(before), registers(after))
            val receiver = if (static) emptyList() else listOf(if (method.name == "show" || method.name == "showDialog") target.parameterTypes.first().toString() else owner)
            assertEquals("$reference", receiver + parameters, target.parameterTypes.map { it.toString() })
            val helper = Class.forName(target.definingClass.removeSurrounding("L", ";").replace('/', '.'), false, loader)
            val found = helper.declaredMethods.firstOrNull {
                it.name == target.name && it.parameterTypes.map(::descriptor) == receiver + parameters && descriptor(it.returnType) == reference.returnType
            }
            assertTrue("$target is not there", found != null && Modifier.isStatic(found.modifiers) && Modifier.isPublic(found.modifiers))
        }
        if (System.getenv("TB32_PROP_SEEDS").isNullOrEmpty()) assertTrue("$moved", moved.size > 40)
    }

    private fun invoke(opcode: Opcode, words: Int, reference: MethodReference, random: Random): Instruction =
        if (words <= 5 && random.nextBoolean()) {
            val r = List(5) { if (it < words) random.nextInt(16) else 0 }
            ImmutableInstruction35c(opcode, words, r[0], r[1], r[2], r[3], r[4], reference)
        } else {
            ImmutableInstruction3rc(MadeDex.range(opcode), random.nextInt(300), words, reference)
        }

    private fun registers(instruction: Instruction): List<Int> = when (instruction) {
        is FiveRegisterInstruction -> listOf(
            instruction.registerC, instruction.registerD, instruction.registerE, instruction.registerF, instruction.registerG,
        ).take(instruction.registerCount)
        is RegisterRangeInstruction -> List(instruction.registerCount) { instruction.startRegister + it }
        else -> error("$instruction")
    }

    // An allocation moves to our class whatever constructor follows, so ours needs every public one of the platform's
    // (android.jar of API 36), each public itself.
    @Test
    fun aSubstituteHasEveryConstructorOfThePlatformsClass() = forAll(CONSTRUCTORS.size) { random ->
        for ((type, parameters) in CONSTRUCTORS.shuffled(random).take(3)) {
            val constructors = Class.forName(type, false, loader).declaredConstructors
            assertTrue(
                "$type has no constructor $parameters",
                constructors.any { Modifier.isPublic(it.modifiers) && it.parameterTypes.joinToString("", transform = ::descriptor) == parameters },
            )
        }
    }

    // f87cc05, 5fc1a49: show and showDialog are named on the archive's own subclass, whose parents may sit in other dex
    // files, and a broken archive may name a class as its own ancestor.
    @Test
    fun aShowIsMovedByWhatTheClassDescendsFrom() = forAll(100) { random ->
        inFolder(RuntimeEnvironment.getApplication(), "lineage") { home ->
            val own = List(1 + random.nextInt(8)) { "Lcom/example/K$it;" }
            val roots = listOf(
                "Landroid/app/Activity;", "Landroid/app/Dialog;", "Landroid/app/AlertDialog;", "Landroid/widget/Toast;",
                "Landroid/app/ListActivity;", "Landroid/view/View;", "Ljava/lang/Object;", "Lcom/example/Missing;",
            )
            val parents = own.associateWith { name -> if (random.nextInt(3) != 0) own.filter { it != name }.randomOrNull(random) ?: roots.random(random) else roots.random(random) }
            // dexlib2 writes no file with a circle inside it; one across two files is what an archive can hold.
            val files = own.mapIndexed { index, name ->
                MadeDex(random).write(File(home, "$index.dex"), listOf(ImmutableClassDef(name, 1, parents.getValue(name), null, null, null, null, null)))
            }
            val lineage = GuestDex.Lineage(files)
            repeat(4) {
                val type = (own + roots).random(random)
                val (name, parameters, result) = SHOWS.random(random)
                val call = ImmutableMethodReference(type, name, parameters, result)
                val opcode = if (random.nextInt(4) == 0) Opcode.INVOKE_SUPER else Opcode.INVOKE_VIRTUAL
                val target = (GuestDex.redirect(invoke(opcode, 1 + parameters.size, call, random), lineage) as? ReferenceInstruction)?.reference as? MethodReference
                val seen = LinkedHashSet<String>()
                var end = type
                while (end in parents && seen.add(end)) end = parents.getValue(end)
                val kind = when (end) {
                    "Landroid/app/Activity;", "Landroid/app/ListActivity;" -> "Landroid/app/Activity;"
                    "Landroid/app/Dialog;", "Landroid/app/AlertDialog;" -> "Landroid/app/Dialog;"
                    "Landroid/widget/Toast;" -> end
                    else -> null
                }
                val fits = if (name == "showDialog") kind == "Landroid/app/Activity;" && result != "I" else kind != null && kind != "Landroid/app/Activity;" && parameters.isEmpty()
                if (fits && opcode == Opcode.INVOKE_VIRTUAL) {
                    assertEquals("$call", "Ldev/armbat/GuestUi;", target?.definingClass)
                    assertEquals("$call", listOf(kind) + parameters, target?.parameterTypes?.map { it.toString() })
                } else {
                    assertNull("$call from $end", target)
                }
            }
        }
    }

    private companion object {
        val SHOWS = listOf(
            Triple("show", emptyList(), "V"),
            Triple("show", listOf("I"), "V"),
            Triple("showDialog", listOf("I"), "V"),
            Triple("showDialog", listOf("I", "Landroid/os/Bundle;"), "Z"),
            Triple("showDialog", listOf("I"), "I"),
        )

        /** The platform classes calls are moved from, and a few that share their method names. */
        val OWNERS = listOf(
            "android.app.PendingIntent", "android.os.Environment", "android.widget.VideoView", "android.os.Process", "java.lang.System",
            "java.lang.Runtime", "android.app.ActivityManager", "android.app.Application", "android.app.AlarmManager",
            "android.app.NotificationManager", "android.app.Notification\$Builder", "android.location.Geocoder",
            "android.content.pm.ShortcutManager", "android.accounts.AccountManager", "android.webkit.WebChromeClient", "java.lang.Class",
            "android.os.UserManager", "android.content.RestrictionsManager", "java.net.URL", "dalvik.system.DexFile", "android.util.Log",
            "android.app.Dialog", "android.app.Activity", "android.widget.Toast", "android.app.Service", "java.lang.ClassLoader",
            "android.content.pm.PackageItemInfo",
        )

        private const val STRING = "Ljava/lang/String;"
        private const val VIEWS = "Landroid/widget/RemoteViews;"
        private const val LOADER = "Ljava/lang/ClassLoader;"
        private const val BUFFER = "Ljava/nio/ByteBuffer;"
        val CONSTRUCTORS = listOf(
            "dev.armbat.GuestDexClassLoader" to "$STRING$STRING$STRING$LOADER",
            "dev.armbat.GuestInMemoryDexClassLoader" to "$BUFFER$LOADER",
            "dev.armbat.GuestInMemoryDexClassLoader" to "[$BUFFER$LOADER",
            "dev.armbat.GuestInMemoryDexClassLoader" to "[$BUFFER$STRING$LOADER",
            "dev.armbat.GuestRemoteViews" to "${STRING}I",
            "dev.armbat.GuestRemoteViews" to "${STRING}II",
            "dev.armbat.GuestRemoteViews" to "$VIEWS$VIEWS",
            "dev.armbat.GuestRemoteViews" to "Ljava/util/Map;",
            "dev.armbat.GuestRemoteViews" to VIEWS,
            "dev.armbat.GuestRemoteViews" to "Landroid/os/Parcel;",
            "dev.armbat.GuestRemoteViews" to "Landroid/widget/RemoteViews\$DrawInstructions;",
            "dev.armbat.GuestMicrophone" to "IIIII",
        )
    }
}
