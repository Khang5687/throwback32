// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.Manifest
import android.net.ConnectivityManager
import android.net.NetworkInfo
import android.os.Messenger
import android.system.ErrnoException
import android.system.OsConstants
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowNetworkInfo
import org.robolectric.util.ReflectionHelpers
import java.io.FileDescriptor
import java.lang.reflect.Method
import java.lang.reflect.Proxy
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.SocketAddress

/**
 * "Play offline": the chosen game hears of no network and reaches none; every
 * other game, and this application itself, keeps the phone's network.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestOfflineTest {
    private val context = RuntimeEnvironment.getApplication()
    private val native = mutableListOf<Boolean>()
    private val before = GuestOffline.native

    @Before
    fun networkInfoStates() {
        // Robolectric leaves the class's static maps out; setDetailedState reads them.
        ReflectionHelpers.callStaticMethod<Any?>(NetworkInfo::class.java, "__staticInitializer__")
    }

    @Before
    fun noNativeLibrary() {
        GuestOffline.native = { native += it }
    }

    @After
    fun online() {
        GuestOffline.end()
        GuestOffline.native = before
    }

    private fun play(game: String) = GuestOffline.start(context, game, 1)

    @Test
    fun onlyTheChosenGameIsOffline() {
        GuestOffline.store(context, GAME, true)
        assertFalse(GuestOffline.decide(context, OTHER, 1).on)

        play(OTHER)
        assertFalse(GuestOffline.on)
        assertEquals(emptyList<Boolean>(), native)

        play(GAME)
        assertTrue(GuestOffline.on)
        play(OTHER)
        assertFalse(GuestOffline.on)
        assertEquals(listOf(true, false), native)

        GuestOffline.store(context, GAME, false)
        play(GAME)
        assertFalse(GuestOffline.on)
    }

    // --- Java sockets and lookups

    private val osType = Class.forName("libcore.io.Os")
    private val calls = mutableListOf<String>()
    private var lookupFlags = 0
    private val os = GuestOfflineOs.wrap(
        osType,
        Proxy.newProxyInstance(osType.classLoader, arrayOf(osType)) { _, method, args ->
            calls += method.name
            if (method.name == "android_getaddrinfo") {
                lookupFlags = flags.getInt(args[1])
            }
            if (method.returnType == Integer.TYPE) 0 else null
        },
    )

    private val hintsType = Class.forName("android.system.StructAddrinfo")
    private val flags get() = hintsType.getDeclaredField("ai_flags").apply { isAccessible = true }

    private fun os(name: String, vararg types: Class<*>): Method = osType.getMethod(name, *types)

    private fun connect(address: InetAddress) =
        reached { os("connect", FileDescriptor::class.java, InetAddress::class.java, Integer.TYPE).invoke(os, FileDescriptor(), address, 80) }

    private fun connect(address: SocketAddress) =
        reached { os("connect", FileDescriptor::class.java, SocketAddress::class.java).invoke(os, FileDescriptor(), address) }

    private fun send(address: InetAddress?) = reached {
        os(
            "sendto", FileDescriptor::class.java, ByteArray::class.java, Integer.TYPE, Integer.TYPE, Integer.TYPE,
            InetAddress::class.java, Integer.TYPE,
        ).invoke(os, FileDescriptor(), ByteArray(1), 0, 1, 0, address, 80)
    }

    /** Whether the platform was asked; a refusal is flight mode's error. */
    private fun reached(call: () -> Unit): Boolean {
        calls.clear()
        val error = runCatching(call).exceptionOrNull()?.cause
        if (error == null) {
            assertEquals(1, calls.size)
            return true
        }
        assertEquals(OsConstants.ENETUNREACH, (error as ErrnoException).errno)
        assertEquals(emptyList<String>(), calls)
        return false
    }

    /** Whether a lookup of [name] may ask a server. */
    private fun asksServer(name: String): Boolean {
        val hints = hintsType.getDeclaredConstructor().apply { isAccessible = true }.newInstance()
        os("android_getaddrinfo", String::class.java, hintsType, Integer.TYPE).invoke(os, name, hints, 0)
        return lookupFlags and OsConstants.AI_NUMERICHOST == 0
    }

    @Test
    fun javaReachesOnlyThisPhone() {
        GuestOffline.store(context, GAME, true)
        play(GAME)
        assertFalse(connect(OUTSIDE))
        assertFalse(connect(InetSocketAddress(OUTSIDE, 80)))
        assertFalse(send(OUTSIDE))
        assertFalse(asksServer("eve.gameloft.com"))

        assertTrue(connect(InetAddress.getByName("127.0.0.1")))
        assertTrue(connect(InetSocketAddress(InetAddress.getByName("::1"), 80)))
        assertTrue(send(null)) // a connected socket
        assertTrue(asksServer("localhost"))
    }

    @Test
    fun anotherGameReachesTheNetwork() {
        GuestOffline.store(context, GAME, true)
        play(OTHER)
        assertTrue(connect(OUTSIDE))
        assertTrue(connect(InetSocketAddress(OUTSIDE, 80)))
        assertTrue(send(OUTSIDE))
        assertTrue(asksServer("eve.gameloft.com"))
    }

    @Test
    fun ourOwnRequestsReachTheNetwork() {
        GuestOffline.store(context, GAME, true)
        play(GAME)
        GuestOffline.ourselves {
            assertTrue(connect(OUTSIDE))
            assertTrue(asksServer("api.github.com"))
        }
        assertFalse(connect(OUTSIDE))
    }

    @Test
    fun errorsOfThePlatformStayTheirOwn() {
        val failing = GuestOfflineOs.wrap(
            osType,
            Proxy.newProxyInstance(osType.classLoader, arrayOf(osType)) { _, _, _ -> throw ErrnoException("connect", OsConstants.ECONNREFUSED) },
        )
        val call = os("connect", FileDescriptor::class.java, SocketAddress::class.java)
        val error = runCatching { call.invoke(failing, FileDescriptor(), InetSocketAddress(OUTSIDE, 80)) }.exceptionOrNull()?.cause
        assertEquals(OsConstants.ECONNREFUSED, (error as ErrnoException).errno)
    }

    // --- What ConnectivityManager says

    private val serviceType = Class.forName("android.net.IConnectivityManager")
    private var asked: Array<Any?>? = null

    @Suppress("DEPRECATION")
    private fun wifi() = ShadowNetworkInfo.newInstance(
        NetworkInfo.DetailedState.CONNECTED, ConnectivityManager.TYPE_WIFI, 0, true, NetworkInfo.State.CONNECTED,
    )

    private val service = GuestOffline.wrap(
        serviceType,
        Proxy.newProxyInstance(serviceType.classLoader, arrayOf(serviceType)) { _, method, args ->
            asked = args
            when (method.name) {
                "getActiveNetworkInfo", "getNetworkInfo" -> wifi()
                "getAllNetworkInfo" -> arrayOf(wifi())
                "getAllNetworks" -> arrayOf(context.getSystemService(ConnectivityManager::class.java).activeNetwork)
                else -> if (method.returnType == java.lang.Boolean.TYPE) true else null
            }
        },
    )

    private fun ask(name: String, service: Any = this.service): Any? {
        val method = serviceType.methods.first { it.name == name }
        val args = method.parameterTypes.map {
            when (it) {
                Integer.TYPE -> 1
                java.lang.Boolean.TYPE -> false
                Messenger::class.java -> game
                else -> null
            }
        }
        return method.invoke(service, *args.toTypedArray())
    }

    private val game = Messenger(android.os.Handler(android.os.Looper.getMainLooper()))

    @Suppress("DEPRECATION")
    @Test
    fun theGameHearsNoNetwork() {
        GuestOffline.store(context, GAME, true)
        play(GAME)
        // Asphalt 8's GL2JNILib.HasConnectivity: getActiveNetworkInfo() is null or not connected.
        assertNull(ask("getActiveNetworkInfo"))
        assertNull(ask("getActiveNetwork"))
        assertFalse((ask("getNetworkInfo") as NetworkInfo).isConnected)
        @Suppress("UNCHECKED_CAST")
        assertFalse((ask("getAllNetworkInfo") as Array<NetworkInfo>).single().isConnected)
        assertArrayEquals(emptyArray<Any>(), ask("getAllNetworks") as Array<*>)
        // A callback is registered, and never hears of the phone's network.
        ask("listenForNetwork")
        assertNotSame(game, asked!!.first { it is Messenger })
    }

    @Suppress("DEPRECATION")
    @Test
    fun anotherGameHearsThePhonesNetwork() {
        GuestOffline.store(context, GAME, true)
        play(OTHER)
        assertTrue((ask("getActiveNetworkInfo") as NetworkInfo).isConnected)
        assertTrue((ask("getNetworkInfo") as NetworkInfo).isConnected)
        assertEquals(1, (ask("getAllNetworks") as Array<*>).size)
        ask("listenForNetwork")
        assertSame(game, asked!!.first { it is Messenger })
    }

    /**
     * Hill Climb Racing in the module, off the screen: Android names the network as blocked, and has none active.
     * InMobi's code, as in the game: a network that is named is asked for its kind.
     */
    @Suppress("DEPRECATION")
    @Test
    fun aBlockedNetworkIsNotNamed() {
        var state = NetworkInfo.DetailedState.CONNECTED
        val answers = OfflineNetwork.unblocked(
            serviceType,
            Proxy.newProxyInstance(serviceType.classLoader, arrayOf(serviceType)) { _, method, args ->
                asked = args
                when (method.name) {
                    "getActiveNetworkInfo", "getNetworkInfo" -> ShadowNetworkInfo.newInstance(
                        state, ConnectivityManager.TYPE_WIFI, 0, true, state == NetworkInfo.DetailedState.CONNECTED,
                    )
                    "listenForNetwork" -> throw SecurityException("the platform's own")
                    else -> null
                }
            },
        )
        assertTrue((ask("getActiveNetworkInfo", answers) as NetworkInfo).isConnected)
        state = NetworkInfo.DetailedState.BLOCKED
        assertNull(ask("getActiveNetworkInfo", answers))
        assertEquals(state, (ask("getNetworkInfo", answers) as NetworkInfo).detailedState)
        // A network that is only on its way has always been named.
        state = NetworkInfo.DetailedState.CONNECTING
        assertEquals(state, (ask("getActiveNetworkInfo", answers) as NetworkInfo).detailedState)
        // The game's requests are its own, and so are Android's errors.
        val error = runCatching { ask("listenForNetwork", answers) }.exceptionOrNull()?.cause
        assertEquals("the platform's own", (error as SecurityException).message)
        assertSame(game, asked!!.first { it is Messenger })
    }

    // --- WebViews

    @Test
    fun onlyAWebViewIsToldThereIsNoInternetPermission() {
        GuestOffline.store(context, GAME, true)
        play(GAME)
        assertFalse(GuestOffline.refusesWebView(Manifest.permission.INTERNET))
        assertThrows(IllegalStateException::class.java) { check(!fromWebView()) }
        play(OTHER)
        assertFalse(fromWebView())
    }

    // Chromium asks its context inside android.webkit.WebView's constructor.
    private fun fromWebView(): Boolean {
        var refused = false
        object : android.webkit.WebView(
            object : android.content.ContextWrapper(context) {
                override fun getApplicationInfo(): android.content.pm.ApplicationInfo {
                    refused = refused || GuestOffline.refusesWebView(Manifest.permission.INTERNET)
                    return super.getApplicationInfo()
                }
            },
        ) {}
        return refused
    }

    private companion object {
        const val GAME = "com.gameloft.android.ANMP.GloftA8HM"
        const val OTHER = "com.example.other"
        val OUTSIDE: InetAddress = InetAddress.getByName("192.0.2.1")
    }
}
