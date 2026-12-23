// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction35c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction3rc
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * A redirected call in range form (the only form for a register above v15)
 * must keep its registers. Telegram calls Environment.getExternalStoragePublicDirectory
 * on v18; with the first register and the count swapped, the patch asked for
 * 18 arguments and ART rejected the whole class.
 */
class GuestDexRedirectTest {
    private val lineage = GuestDex.Lineage(emptyList())

    @Test
    fun staticRangeRedirectKeepsRegisters() {
        val call = ImmutableInstruction3rc(
            Opcode.INVOKE_STATIC_RANGE,
            18,
            1,
            ImmutableMethodReference(
                "Landroid/os/Environment;",
                "getExternalStoragePublicDirectory",
                listOf("Ljava/lang/String;"),
                "Ljava/io/File;",
            ),
        )

        val moved = GuestDex.redirect(call, lineage) as Instruction3rc

        assertEquals(Opcode.INVOKE_STATIC_RANGE, moved.opcode)
        assertEquals(18, moved.startRegister)
        assertEquals(1, moved.registerCount)
        assertEquals("Ldev/armbat/GuestEnvironment;", (moved.reference as MethodReference).definingClass)
    }

    @Test
    fun instanceRangeRedirectKeepsReceiverAndArguments() {
        val call = ImmutableInstruction3rc(
            Opcode.INVOKE_VIRTUAL_RANGE,
            20,
            2,
            ImmutableMethodReference(
                "Landroid/widget/VideoView;",
                "setVideoPath",
                listOf("Ljava/lang/String;"),
                "V",
            ),
        )

        val moved = GuestDex.redirect(call, lineage) as Instruction3rc

        assertEquals(Opcode.INVOKE_STATIC_RANGE, moved.opcode)
        assertEquals(20, moved.startRegister)
        assertEquals(2, moved.registerCount)
        assertEquals("Ldev/armbat/GuestMedia;", (moved.reference as MethodReference).definingClass)
    }

    /**
     * Netflix and Instagram's SoLoader load their libraries by file path; the
     * call has to reach a static helper that exists with the receiver first,
     * or the patched class fails with NoSuchMethodError at the first load.
     */
    @Test
    fun loadByPathReachesGuestLibraries() {
        val runtimeLoad = ImmutableInstruction35c(
            Opcode.INVOKE_VIRTUAL, 2, 3, 4, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/Runtime;", "load", listOf("Ljava/lang/String;"), "V"),
        )
        val systemLoad = ImmutableInstruction35c(
            Opcode.INVOKE_STATIC, 1, 4, 0, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/System;", "load", listOf("Ljava/lang/String;"), "V"),
        )

        for ((call, receiver) in listOf(runtimeLoad to true, systemLoad to false)) {
            val moved = GuestDex.redirect(call, lineage) as Instruction35c
            val target = moved.reference as MethodReference
            assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
            assertEquals(call.registerC, moved.registerC)
            assertEquals(call.registerCount, moved.registerCount)
            assertEquals("Ldev/armbat/GuestLibraries;", target.definingClass)
            val parameters = if (receiver) {
                arrayOf(Runtime::class.java, String::class.java)
            } else {
                arrayOf(String::class.java)
            }
            val helper = GuestLibraries::class.java.getMethod(target.name, *parameters)
            assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
        }
    }

    /** System.loadLibrary already reaches the archive through the class loader. */
    @Test
    fun loadLibraryIsNotRedirected() {
        val call = ImmutableInstruction35c(
            Opcode.INVOKE_STATIC, 1, 0, 0, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/System;", "loadLibrary", listOf("Ljava/lang/String;"), "V"),
        )

        assertNull(GuestDex.redirect(call, lineage))
    }

    /**
     * Facebook's SoLoader asks Process.is64Bit and System.getenv("LD_LIBRARY_PATH")
     * to choose its ABIs and system library folders. Both calls have to reach a
     * static GuestProcess helper with the same prototype, or the patched class
     * fails with NoSuchMethodError; getenv() without a name stays the platform's.
     */
    @Test
    fun bitnessCallsReachGuestProcess() {
        val calls = listOf(
            ImmutableMethodReference("Landroid/os/Process;", "is64Bit", emptyList<String>(), "Z"),
            ImmutableMethodReference("Ljava/lang/System;", "getenv", listOf("Ljava/lang/String;"), "Ljava/lang/String;"),
        )
        for (reference in calls) {
            val call = ImmutableInstruction35c(Opcode.INVOKE_STATIC, reference.parameterTypes.size, 3, 0, 0, 0, 0, reference)

            val moved = GuestDex.redirect(call, lineage) as Instruction35c
            val target = moved.reference as MethodReference

            assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
            assertEquals(call.registerC, moved.registerC)
            assertEquals("Ldev/armbat/GuestProcess;", target.definingClass)
            val parameters = target.parameterTypes.map { Class.forName(it.toString().removePrefix("L").removeSuffix(";").replace('/', '.')) }
            val helper = GuestProcess::class.java.getMethod(target.name, *parameters.toTypedArray())
            assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
            assertEquals(reference.returnType, descriptor(helper.returnType))
        }

        val wholeMap = ImmutableInstruction35c(
            Opcode.INVOKE_STATIC, 0, 0, 0, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/System;", "getenv", emptyList<String>(), "Ljava/util/Map;"),
        )
        assertNull(GuestDex.redirect(wholeMap, lineage))
    }

    /**
     * VLC asks Environment.isExternalStorageManager before it scans for media
     * and sends the user to the container's Settings page when the answer is
     * no. The redirect goes by name, so both forms (with and without a File)
     * have to reach a static GuestEnvironment helper with the same prototype,
     * or the patched class fails with NoSuchMethodError.
     */
    @Test
    fun storageManagerQueriesReachGuestEnvironment() {
        val calls = listOf(
            ImmutableMethodReference("Landroid/os/Environment;", "isExternalStorageManager", emptyList<String>(), "Z"),
            ImmutableMethodReference("Landroid/os/Environment;", "isExternalStorageManager", listOf("Ljava/io/File;"), "Z"),
        )
        for (reference in calls) {
            val call = ImmutableInstruction35c(Opcode.INVOKE_STATIC, reference.parameterTypes.size, 3, 0, 0, 0, 0, reference)

            val moved = GuestDex.redirect(call, lineage) as Instruction35c
            val target = moved.reference as MethodReference

            assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
            assertEquals("Ldev/armbat/GuestEnvironment;", target.definingClass)
            val parameters = target.parameterTypes.map { Class.forName(it.toString().removePrefix("L").removeSuffix(";").replace('/', '.')) }
            val helper = GuestEnvironment::class.java.getMethod(target.name, *parameters.toTypedArray())
            assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
            assertEquals(reference.returnType, descriptor(helper.returnType))
        }
    }

    /**
     * Class.getDeclaredField in both invoke forms has to become a static call
     * on the same registers to a GuestReflection helper of the matching
     * prototype, or every class that reflects fails verification. The other
     * Class lookups stay the platform's.
     */
    @Test
    fun declaredFieldLookupReachesGuestReflection() {
        val reference = ImmutableMethodReference(
            "Ljava/lang/Class;", "getDeclaredField", listOf("Ljava/lang/String;"), "Ljava/lang/reflect/Field;",
        )
        val short = GuestDex.redirect(
            ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 2, 4, 5, 0, 0, 0, reference),
            lineage,
        ) as Instruction35c
        val range = GuestDex.redirect(
            ImmutableInstruction3rc(Opcode.INVOKE_VIRTUAL_RANGE, 17, 2, reference),
            lineage,
        ) as Instruction3rc

        assertEquals(Opcode.INVOKE_STATIC, short.opcode)
        assertEquals(4, short.registerC)
        assertEquals(5, short.registerD)
        assertEquals(Opcode.INVOKE_STATIC_RANGE, range.opcode)
        assertEquals(17, range.startRegister)
        assertEquals(2, range.registerCount)
        val target = short.reference as MethodReference
        assertEquals("Ldev/armbat/GuestReflection;", target.definingClass)
        val helper = GuestReflection::class.java.getMethod(target.name, Class::class.java, String::class.java)
        assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
        assertEquals(java.lang.reflect.Field::class.java, helper.returnType)

        val method = ImmutableMethodReference(
            "Ljava/lang/Class;", "getDeclaredMethod",
            listOf("Ljava/lang/String;", "[Ljava/lang/Class;"), "Ljava/lang/reflect/Method;",
        )
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 3, 1, 2, 3, 0, 0, method), lineage))
    }

    /**
     * A guest asking the platform for its own managed configuration throws
     * (SecurityException from UserManager, "No such package" from
     * RestrictionsManager), so both calls must become static calls on the same
     * registers to GuestRestrictions helpers whose prototype the verifier
     * accepts. The no-argument getApplicationRestrictions forms stay the
     * platform's: they name the process's own package.
     */
    @Test
    fun ownRestrictionLookupsReachGuestRestrictions() {
        val user = ImmutableMethodReference(
            "Landroid/os/UserManager;", "getApplicationRestrictions",
            listOf("Ljava/lang/String;"), "Landroid/os/Bundle;",
        )
        val manifest = ImmutableMethodReference(
            "Landroid/content/RestrictionsManager;", "getManifestRestrictions",
            listOf("Ljava/lang/String;"), "Ljava/util/List;",
        )
        val short = GuestDex.redirect(
            ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 2, 0, 1, 0, 0, 0, user),
            lineage,
        ) as Instruction35c
        val range = GuestDex.redirect(
            ImmutableInstruction3rc(Opcode.INVOKE_VIRTUAL_RANGE, 10, 2, manifest),
            lineage,
        ) as Instruction3rc

        assertEquals(Opcode.INVOKE_STATIC, short.opcode)
        assertEquals(0, short.registerC)
        assertEquals(1, short.registerD)
        assertEquals(Opcode.INVOKE_STATIC_RANGE, range.opcode)
        assertEquals(10, range.startRegister)
        assertEquals(2, range.registerCount)
        val userTarget = short.reference as MethodReference
        val manifestTarget = range.reference as MethodReference
        assertEquals("Ldev/armbat/GuestRestrictions;", userTarget.definingClass)
        assertEquals("Ldev/armbat/GuestRestrictions;", manifestTarget.definingClass)
        val userHelper = GuestRestrictions::class.java.getMethod(
            userTarget.name, android.os.UserManager::class.java, String::class.java,
        )
        val manifestHelper = GuestRestrictions::class.java.getMethod(
            manifestTarget.name, android.content.RestrictionsManager::class.java, String::class.java,
        )
        assertTrue(java.lang.reflect.Modifier.isStatic(userHelper.modifiers))
        assertTrue(java.lang.reflect.Modifier.isStatic(manifestHelper.modifiers))
        assertEquals(android.os.Bundle::class.java, userHelper.returnType)
        assertEquals(java.util.List::class.java, manifestHelper.returnType)

        val ownForm = ImmutableMethodReference(
            "Landroid/os/UserManager;", "getApplicationRestrictions", emptyList(), "Landroid/os/Bundle;",
        )
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 3, 0, 0, 0, 0, ownForm), lineage))
    }

    @Test
    fun alarmCancelReachesGuestAlarms() {
        val call = ImmutableInstruction35c(
            Opcode.INVOKE_VIRTUAL, 2, 1, 2, 0, 0, 0,
            ImmutableMethodReference("Landroid/app/AlarmManager;", "cancel", listOf("Landroid/app/PendingIntent;"), "V"),
        )

        val moved = GuestDex.redirect(call, lineage) as Instruction35c
        val target = moved.reference as MethodReference

        assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
        assertEquals(1, moved.registerC)
        assertEquals(2, moved.registerD)
        val helper = GuestAlarms::class.java.getMethod(
            target.name,
            android.app.AlarmManager::class.java,
            android.app.PendingIntent::class.java,
        )
        assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
    }

    /**
     * Each exact-alarm and notify call the rewrite moves must land on a static
     * helper with the receiver first and the same parameters; a missing one is
     * a NoSuchMethodError in the archive's first alarm or notification. The
     * listener form of setExact needs no permission and stays where it is.
     */
    @Test
    fun exactAlarmAndNotifyCallsReachStaticHelpers() {
        val calls = listOf(
            Triple("Landroid/app/AlarmManager;", "canScheduleExactAlarms", emptyList<String>()) to "Z",
            Triple("Landroid/app/AlarmManager;", "setExact", listOf("I", "J", "Landroid/app/PendingIntent;")) to "V",
            Triple("Landroid/app/AlarmManager;", "setExactAndAllowWhileIdle", listOf("I", "J", "Landroid/app/PendingIntent;")) to "V",
            Triple(
                "Landroid/app/AlarmManager;",
                "setAlarmClock",
                listOf("Landroid/app/AlarmManager\$AlarmClockInfo;", "Landroid/app/PendingIntent;"),
            ) to "V",
            Triple("Landroid/app/NotificationManager;", "notify", listOf("I", "Landroid/app/Notification;")) to "V",
            Triple(
                "Landroid/app/NotificationManager;",
                "notify",
                listOf("Ljava/lang/String;", "I", "Landroid/app/Notification;"),
            ) to "V",
            Triple("Landroid/app/NotificationManager;", "cancel", listOf("I")) to "V",
            Triple("Landroid/app/NotificationManager;", "cancel", listOf("Ljava/lang/String;", "I")) to "V",
        )
        for ((call, returnType) in calls) {
            assertReachesStaticHelper(call, returnType)
        }

        val listener = ImmutableInstruction3rc(
            Opcode.INVOKE_VIRTUAL_RANGE,
            10,
            7,
            ImmutableMethodReference(
                "Landroid/app/AlarmManager;",
                "setExact",
                listOf("I", "J", "Ljava/lang/String;", "Landroid/app/AlarmManager\$OnAlarmListener;", "Landroid/os/Handler;"),
                "V",
            ),
        )
        assertNull(GuestDex.redirect(listener, lineage))
    }

    /**
     * Every Geocoder lookup and shortcut call the rewrite moves has a helper
     * with the platform's own parameters.
     */
    @Test
    fun geocoderAndShortcutCallsReachStaticHelpers() {
        val moved = listOf(
            android.location.Geocoder::class.java to setOf("getFromLocation", "getFromLocationName"),
            android.content.pm.ShortcutManager::class.java to setOf(
                "setDynamicShortcuts", "addDynamicShortcuts", "pushDynamicShortcut", "updateShortcuts",
                "removeDynamicShortcuts", "removeAllDynamicShortcuts", "getDynamicShortcuts",
                "isRequestPinShortcutSupported", "requestPinShortcut",
            ),
        )
        for ((type, names) in moved) {
            val calls = type.methods.filter { it.name in names }
            assertEquals(names, calls.map { it.name }.toSet())
            for (call in calls) {
                assertReachesStaticHelper(
                    Triple(descriptor(type), call.name, call.parameterTypes.map { descriptor(it) }),
                    descriptor(call.returnType),
                )
            }
        }
    }

    /**
     * Each AccountManager call the rewrite moves must land on a GuestAccounts
     * helper with the receiver first; a missing one is a NoSuchMethodError
     * where Shazam adds its sync account in MainActivity.onCreate. The
     * authenticator's own calls (getAuthToken) stay with the platform.
     */
    @Test
    fun accountCallsReachGuestAccounts() {
        val account = "Landroid/accounts/Account;"
        val string = "Ljava/lang/String;"
        val calls = listOf(
            Triple("addAccountExplicitly", listOf(account, string, "Landroid/os/Bundle;"), "Z"),
            Triple("addAccountExplicitly", listOf(account, string, "Landroid/os/Bundle;", "Ljava/util/Map;"), "Z"),
            Triple("removeAccountExplicitly", listOf(account), "Z"),
            Triple("getAccountsByType", listOf(string), "[$account"),
            Triple("getAccounts", emptyList(), "[$account"),
            Triple("getUserData", listOf(account, string), string),
            Triple("setUserData", listOf(account, string, string), "V"),
            Triple("getPassword", listOf(account), string),
            Triple("setPassword", listOf(account, string), "V"),
            Triple("clearPassword", listOf(account), "V"),
            Triple("peekAuthToken", listOf(account, string), string),
            Triple("setAuthToken", listOf(account, string, string), "V"),
            Triple("invalidateAuthToken", listOf(string, string), "V"),
        )
        for ((name, parameters, returnType) in calls) {
            val target = assertReachesStaticHelper(Triple("Landroid/accounts/AccountManager;", name, parameters), returnType)
            assertEquals("Ldev/armbat/GuestAccounts;", target.definingClass)
        }

        val token = ImmutableInstruction3rc(
            Opcode.INVOKE_VIRTUAL_RANGE,
            10,
            7,
            ImmutableMethodReference(
                "Landroid/accounts/AccountManager;",
                "getAuthToken",
                listOf(account, string, "Landroid/os/Bundle;", "Z", "Landroid/accounts/AccountManagerCallback;", "Landroid/os/Handler;"),
                "Landroid/accounts/AccountManagerFuture;",
            ),
        )
        assertNull(GuestDex.redirect(token, lineage))
    }

    /**
     * Facebook Lite serves its unpacked dex through DexFile class lookups of
     * its own loader; each form must become a static GuestDexFiles call on the
     * same registers that the verifier accepts, or that dex keeps its
     * unrewritten PendingIntent calls. Other DexFile calls stay the platform's.
     */
    @Test
    fun dexFileClassLookupsReachGuestDexFiles() {
        val dexFile = "Ldalvik/system/DexFile;"
        val string = "Ljava/lang/String;"
        val loader = "Ljava/lang/ClassLoader;"
        for (parameters in listOf(listOf(string, loader), listOf(string, loader, "Ljava/util/List;"))) {
            val name = if (parameters.size == 3) "loadClassBinaryName" else "loadClass"
            val target = assertReachesStaticHelper(Triple(dexFile, name, parameters), "Ljava/lang/Class;")
            assertEquals("Ldev/armbat/GuestDexFiles;", target.definingClass)
        }
        assertReachesStaticHelper(Triple(dexFile, "loadClassBinaryName", listOf(string, loader)), "Ljava/lang/Class;")
        val entries = ImmutableMethodReference(dexFile, "entries", emptyList(), "Ljava/util/Enumeration;")
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 3, 0, 0, 0, 0, entries), lineage))
    }

    /**
     * Stack's availability box is Google's platform ErrorDialogFragment.show;
     * the support one is the other path. Both land on GuestUi.show(fragment,
     * manager, tag). A game's own DialogFragment.show(FragmentManager, String)
     * must not move.
     */
    @Test
    fun googleErrorFragmentShowReachesGuestUi() {
        val google = listOf(
            "Lcom/google/android/gms/common/ErrorDialogFragment;" to "Landroid/app/FragmentManager;",
            "Lcom/google/android/gms/common/SupportErrorDialogFragment;" to "Landroid/support/v4/app/FragmentManager;",
        )
        for ((owner, manager) in google) {
            for (range in listOf(false, true)) {
                val reference = ImmutableMethodReference(
                    owner,
                    "show",
                    listOf(manager, "Ljava/lang/String;"),
                    "V",
                )
                val call = if (range) {
                    ImmutableInstruction3rc(Opcode.INVOKE_VIRTUAL_RANGE, 20, 3, reference)
                } else {
                    ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 3, 5, 6, 7, 0, 0, reference)
                }

                val moved = GuestDex.redirect(call, lineage) as ReferenceInstruction
                val target = moved.reference as MethodReference

                assertEquals(
                    if (range) Opcode.INVOKE_STATIC_RANGE else Opcode.INVOKE_STATIC,
                    moved.opcode,
                )
                assertEquals("Ldev/armbat/GuestUi;", target.definingClass)
                assertEquals("show", target.name)
                assertEquals(
                    listOf("Ljava/lang/Object;", "Ljava/lang/Object;", "Ljava/lang/String;"),
                    target.parameterTypes.map { it.toString() },
                )
                assertEquals("V", target.returnType)
                if (range) {
                    assertEquals(20, (moved as Instruction3rc).startRegister)
                    assertEquals(3, moved.registerCount)
                } else {
                    assertEquals(5, (moved as Instruction35c).registerC)
                    assertEquals(6, moved.registerD)
                    assertEquals(7, moved.registerE)
                    assertEquals(3, moved.registerCount)
                }
            }
        }

        val own = ImmutableMethodReference(
            "Lcom/example/GameDialogFragment;",
            "show",
            listOf("Landroid/app/FragmentManager;", "Ljava/lang/String;"),
            "V",
        )
        assertNull(
            "a game's own DialogFragment.show must stay",
            GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 3, 3, 4, 5, 0, 0, own), lineage),
        )
        assertNull(
            "a game's own show(String) is not the Google call",
            GuestDex.redirect(
                ImmutableInstruction35c(
                    Opcode.INVOKE_VIRTUAL, 2, 3, 4, 0, 0, 0,
                    ImmutableMethodReference("Lcom/example/Other;", "show", listOf("Ljava/lang/String;"), "V"),
                ),
                lineage,
            ),
        )
    }

    /** Moves a range call and checks a static helper with the receiver first takes it. */
    private fun assertReachesStaticHelper(call: Triple<String, String, List<String>>, returnType: String): MethodReference {
        val (owner, name, parameters) = call
        val instruction = ImmutableInstruction3rc(
            Opcode.INVOKE_VIRTUAL_RANGE,
            10,
            parameters.sumOf { if (it == "J" || it == "D") 2 else 1 } + 1,
            ImmutableMethodReference(owner, name, parameters, returnType),
        )

        val moved = GuestDex.redirect(instruction, lineage) as Instruction3rc
        val target = moved.reference as MethodReference

        assertEquals(Opcode.INVOKE_STATIC_RANGE, moved.opcode)
        assertEquals(10, moved.startRegister)
        val helperClass = Class.forName(target.definingClass.removePrefix("L").removeSuffix(";").replace('/', '.'))
        val helper = helperClass.methods.single { method ->
            method.name == name &&
                method.parameterTypes.map { descriptor(it) } == target.parameterTypes.map { it.toString() }
        }
        assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
        assertEquals(returnType, descriptor(helper.returnType))
        return target
    }

    private fun descriptor(type: Class<*>): String = when {
        type == Void.TYPE -> "V"
        type.isArray -> "[" + descriptor(type.componentType!!)
        type == Integer.TYPE -> "I"
        type == java.lang.Long.TYPE -> "J"
        type == java.lang.Boolean.TYPE -> "Z"
        type == java.lang.Double.TYPE -> "D"
        else -> "L" + type.name.replace('.', '/') + ";"
    }
}
