// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.android.tools.smali.dexlib2.Opcodes
import com.android.tools.smali.dexlib2.dexbacked.DexBackedDexFile
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * The container's TelephonyManager stands in for the platform's, so a method it lacks is a NoSuchMethodError in a game.
 * InMobi's ads call getNeighboringCellInfo, which left the SDK and is still in the platform (Clash Of Zombies, City Run).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestTelephonyTest {
    @Test
    fun everyMethodOfAndroid4IsThere() {
        val bytes = RuntimeEnvironment.getApplication().assets.open("guestplatform.dex").use { it.readBytes() }
        val ours = DexBackedDexFile(Opcodes.getDefault(), bytes).classes.single { it.type == "Landroid/telephony/TelephonyManager;" }
        val there = ours.virtualMethods.map { method -> method.name + method.parameterTypes.joinToString("", "(", ")") + method.returnType }.toSet()
        assertEquals(emptyList<String>(), ANDROID_4 - there)
    }

    private companion object {
        /** The public methods up to API 20, from the SDK's api-versions.xml, removed ones included. */
        val ANDROID_4 = listOf(
            "getAllCellInfo()Ljava/util/List;",
            "getCallState()I",
            "getCellLocation()Landroid/telephony/CellLocation;",
            "getDataActivity()I",
            "getDataState()I",
            "getDeviceId()Ljava/lang/String;",
            "getDeviceSoftwareVersion()Ljava/lang/String;",
            "getGroupIdLevel1()Ljava/lang/String;",
            "getLine1Number()Ljava/lang/String;",
            "getMmsUAProfUrl()Ljava/lang/String;",
            "getMmsUserAgent()Ljava/lang/String;",
            "getNeighboringCellInfo()Ljava/util/List;",
            "getNetworkCountryIso()Ljava/lang/String;",
            "getNetworkOperator()Ljava/lang/String;",
            "getNetworkOperatorName()Ljava/lang/String;",
            "getNetworkType()I",
            "getPhoneType()I",
            "getSimCountryIso()Ljava/lang/String;",
            "getSimOperator()Ljava/lang/String;",
            "getSimOperatorName()Ljava/lang/String;",
            "getSimSerialNumber()Ljava/lang/String;",
            "getSimState()I",
            "getSubscriberId()Ljava/lang/String;",
            "getVoiceMailAlphaTag()Ljava/lang/String;",
            "getVoiceMailNumber()Ljava/lang/String;",
            "hasIccCard()Z",
            "isNetworkRoaming()Z",
            "listen(Landroid/telephony/PhoneStateListener;I)V",
        )
    }
}
