// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.ComponentName
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.io.File
import java.nio.file.Files
import javax.tools.ToolProvider

/**
 * A native game's picture belongs to its window, not to a view in it. Minecraft PE sets an empty content view each time
 * it opens the keyboard; the container's NativeActivity had the surface in the content, and the screen stayed black.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class NativeWindowTest {
    private val host = Robolectric.buildActivity(Activity::class.java).setup().get()

    /** The class game.[name] of [Compiled], up to its onCreate, with its decor in the container's window as GuestLauncher puts it there. */
    private fun game(name: String): Activity {
        val type = Compiled.loader().loadClass("game.$name").asSubclass(Activity::class.java)
        val app = RuntimeEnvironment.getApplication()
        shadowOf(app.packageManager).addActivityIfNotPresent(ComponentName(app, type.name))
        val game = Robolectric.buildActivity(type).create().get()
        host.setContentView(FrameLayout(host).apply { addView(game.window.decorView) })
        return game
    }

    /** What the native side has been told of its window. */
    private fun Activity.told(): List<*> =
        javaClass.classLoader!!.loadClass("dev.armbat.GuestNatives").getField("CALLS").get(null) as List<*>

    private fun surfaces(view: View): List<SurfaceView> = when (view) {
        is SurfaceView -> listOf(view)
        is ViewGroup -> (0 until view.childCount).flatMap { surfaces(view.getChildAt(it)) }
        else -> emptyList()
    }

    /** Android gives a view that shows its surface, and takes it when the view leaves the window. */
    private fun giveSurfaces(game: Activity) {
        for (view in surfaces(game.window.decorView).filter { it.isShown }) {
            val holder = view.holder
            fun callbacks() = shadowOf(view).fakeSurfaceHolder.callbacks.toList()
            callbacks().forEach { it.surfaceCreated(holder) }
            view.addOnAttachStateChangeListener(object : View.OnAttachStateChangeListener {
                override fun onViewAttachedToWindow(view: View) = Unit

                override fun onViewDetachedFromWindow(view: View) = callbacks().forEach { it.surfaceDestroyed(holder) }
            })
        }
    }

    @Test
    fun theWindowOutlivesTheContent() {
        val game = game("Keyboard")
        giveSurfaces(game)
        assertEquals(listOf("windowCreated"), game.told())
        repeat(2) { game.javaClass.getMethod("showKeyboard").invoke(game) }
        assertEquals("the keyboard took the window", listOf("windowCreated"), game.told())
        val content = game.findViewById<ViewGroup>(android.R.id.content).getChildAt(0)
        assertNotNull("the game hangs its text field on it", content.windowToken)
    }

    @Test
    fun noContentLiesOverThePicture() {
        val game = game("Keyboard")
        game.javaClass.getMethod("showKeyboard").invoke(game)
        val decor = game.window.decorView as ViewGroup
        val order = (0 until decor.childCount).map { surfaces(decor.getChildAt(it)).isNotEmpty() }
        assertTrue("the surface is drawn last: $order", order.last())
    }

    /** Unity draws on a view of its own and gives the window's surface back; a second window would confuse it. */
    @Test
    fun aGameWithViewsOfItsOwnGetsNoWindow() {
        val game = game("OwnViews")
        giveSurfaces(game)
        assertEquals(emptyList<String>(), game.told())
    }

    /** Unreal Engine 4 and KOReader show a surface of their own and hand its callbacks to NativeActivity. */
    @Test
    fun aSurfaceTheGameHandsOverIsItsWindow() {
        val game = game("OwnSurface")
        giveSurfaces(game)
        assertEquals(listOf("windowCreated"), game.told())
    }

    /** The class carries a platform name, so it is on no class path here and is compiled from its source. */
    private object Compiled {
        private const val STAND_IN = "platform/src/android/app/NativeActivity.java"

        private const val NATIVES = """
            package dev.armbat;
            public final class GuestNatives {
                public static final GuestNatives INSTANCE = new GuestNatives();
                public static final java.util.List<String> CALLS = new java.util.ArrayList<>();
                public void activity(Object activity) {}
                public void create(byte[] state) {}
                public void lifecycle(int event) {}
                public void windowCreated(android.view.Surface surface) { CALLS.add("windowCreated"); }
                public void windowDestroyed() { CALLS.add("windowDestroyed"); }
            }"""

        private const val KEYBOARD = """
            package game;
            public class Keyboard extends android.app.NativeActivity {
                public void showKeyboard() { setContentView(new android.widget.LinearLayout(this)); }
            }"""

        private const val OWN_VIEWS = """
            package game;
            public class OwnViews extends android.app.NativeActivity {
                @Override protected void onCreate(android.os.Bundle state) {
                    super.onCreate(state);
                    getWindow().takeSurface(null);
                    setContentView(new android.view.View(this));
                }
            }"""

        private const val OWN_SURFACE = """
            package game;
            import android.view.SurfaceHolder;
            public class OwnSurface extends android.app.NativeActivity {
                @Override protected void onCreate(android.os.Bundle state) {
                    super.onCreate(state);
                    getWindow().takeSurface(null);
                    android.view.SurfaceView view = new android.view.SurfaceView(this);
                    view.getHolder().addCallback(this);
                    setContentView(view);
                }
                @Override public void surfaceCreated(SurfaceHolder holder) { super.surfaceCreated(holder); }
                @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                    super.surfaceChanged(holder, format, width, height);
                }
                @Override public void surfaceDestroyed(SurfaceHolder holder) { super.surfaceDestroyed(holder); }
            }"""

        private val classes: Map<String, ByteArray> by lazy {
            val folder = Files.createTempDirectory("native-window").toFile()
            try {
                fun source(path: String, text: String) =
                    File(folder, path).apply { parentFile!!.mkdirs(); writeText(text) }.path
                // Gradle runs the tests in app/.
                val standIn = generateSequence(File("").absoluteFile) { it.parentFile }.map { File(it, STAND_IN) }.first { it.exists() }
                val out = File(folder, "out").apply { mkdirs() }
                val failed = ToolProvider.getSystemJavaCompiler().run(
                    null, null, null, "-nowarn", "-proc:none", "-cp", System.getProperty("java.class.path"), "-d", out.path,
                    standIn.path,
                    source("dev/armbat/GuestNatives.java", NATIVES),
                    source("game/Keyboard.java", KEYBOARD),
                    source("game/OwnViews.java", OWN_VIEWS),
                    source("game/OwnSurface.java", OWN_SURFACE),
                )
                check(failed == 0) { "javac: $failed" }
                out.walk().filter { it.isFile }
                    .associate { it.relativeTo(out).path.removeSuffix(".class").replace(File.separatorChar, '.') to it.readBytes() }
            } finally {
                folder.deleteRecursively()
            }
        }

        /** The guest's class loader: these classes are its own, whatever its parent has under their names. */
        fun loader(): ClassLoader = object : ClassLoader(NativeWindowTest::class.java.classLoader) {
            override fun loadClass(name: String, resolve: Boolean): Class<*> {
                val bytes = classes[name] ?: return super.loadClass(name, resolve)
                return findLoadedClass(name) ?: defineClass(name, bytes, 0, bytes.size)
            }
        }
    }
}
