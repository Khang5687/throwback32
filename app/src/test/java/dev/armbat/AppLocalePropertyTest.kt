// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.ContextWrapper
import android.content.res.Configuration
import java.util.Locale
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class AppLocalePropertyTest {
    /** The activity's context, which keeps what is laid over the phone's configuration. */
    private class Base(context: Context) : ContextWrapper(context) {
        var over: Configuration? = null

        override fun createConfigurationContext(overrideConfiguration: Configuration): Context {
            over = Configuration(overrideConfiguration)
            return this
        }
    }

    private fun phone(random: Random) = Configuration().apply {
        fontScale = listOf(0.85f, 1f, 1.3f).random(random)
        uiMode = Configuration.UI_MODE_TYPE_NORMAL or listOf(Configuration.UI_MODE_NIGHT_YES, Configuration.UI_MODE_NIGHT_NO).random(random)
        orientation = 1 + random.nextInt(2)
        screenWidthDp = 300 + random.nextInt(700)
        screenHeightDp = 300 + random.nextInt(700)
        smallestScreenWidthDp = 300
        densityDpi = listOf(320, 480, 640).random(random)
        keyboard = Configuration.KEYBOARD_NOKEYS
        touchscreen = Configuration.TOUCHSCREEN_FINGER
        mcc = 400 + random.nextInt(99)
        setLocale(listOf(Locale.US, Locale("vi", "VN"), Locale("ar")).random(random))
    }

    /** The app's own language changes the language alone: dark mode, text size and window follow the phone as it turns. */
    @Test
    fun onlyTheLanguageIsLaidOver() = forAll { random ->
        val tag = listOf("", "vi", "de", "ar", "zh-Hant-TW", "pt-BR").random(random)
        val app = RuntimeEnvironment.getApplication()
        app.getSharedPreferences("armbat", Context.MODE_PRIVATE).edit().putString("locale", tag).commit()
        app.resources.configuration.setTo(phone(random))
        val base = Base(app)
        AppLocale.wrap(base)
        val later = phone(random)
        // The platform lays an override over the phone's configuration with updateFrom, now and at each change.
        val seen = Configuration(later).apply { base.over?.let { updateFrom(it) } }
        val expected = Configuration(later).apply { if (tag.isNotEmpty()) setLocale(Locale.forLanguageTag(tag)) }
        assertEquals(expected, seen)
    }
}
