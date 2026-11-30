// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.UiModeManager
import android.content.Context
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.platform.LocalContext

/**
 * The container's own look, in one place: Material 3 with the phone's
 * wallpaper colours (dynamic colour is there on every release minSdk 31
 * allows), light or dark as the system is set or as Settings > Theme picks
 * ([AppNightMode]). Every screen of the shell and
 * of the crash report reads its colours, type and shapes from [MaterialTheme],
 * so a later restyle is a change here and nowhere else.
 *
 * It themes Compose only. A guest activity never sees it: the container's
 * window theme (Theme.Armbat) is left as it was, and a guest's theme is built
 * from its own archive (GuestLauncher.childTheme).
 */
@Composable
fun AppTheme(dark: Boolean = isSystemInDarkTheme(), content: @Composable () -> Unit) {
    val context = LocalContext.current
    val colors = remember(context, dark) {
        if (dark) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
    }
    MaterialTheme(colorScheme = colors, content = content)
}

/**
 * Settings > Theme: the shell light or dark whatever the phone is set to, or
 * as the phone is. Android 12 keeps a night mode per application
 * (UiModeManager.setApplicationNightMode) and puts it in the app's own
 * configuration, where [AppTheme] reads it, and recreates the activity when it
 * changes. The platform has no getter for it, so the choice is also kept in the
 * app's preferences. It is the whole application's: a game the container runs
 * sees it as the phone's night mode too.
 */
object AppNightMode {
    enum class Mode(val platform: Int) {
        // MODE_NIGHT_AUTO clears the app's own mode: the phone's applies.
        SYSTEM(UiModeManager.MODE_NIGHT_AUTO),
        LIGHT(UiModeManager.MODE_NIGHT_NO),
        DARK(UiModeManager.MODE_NIGHT_YES),
    }

    private const val PREFS = "armbat"
    private const val KEY = "night_mode"

    fun current(context: Context): Mode =
        preferences(context).getString(KEY, null)?.let { name -> Mode.entries.firstOrNull { it.name == name } } ?: Mode.SYSTEM

    fun set(context: Context, mode: Mode) {
        preferences(context).edit().putString(KEY, mode.name).apply()
        context.getSystemService(UiModeManager::class.java)?.setApplicationNightMode(mode.platform)
    }

    private fun preferences(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
}

/**
 * Logo C (design/logo-c.svg): a rounded tile with a bold T cut out of it,
 * the T's top bar ending in a back arrow. [cut] is drawn over the tile where
 * the SVG masks it, so it has to be the colour behind the mark.
 */
@Composable
fun AppMark(
    modifier: Modifier = Modifier,
    tile: Color = MaterialTheme.colorScheme.onSurface,
    cut: Color = MaterialTheme.colorScheme.surface,
) {
    val glyph = remember { PathParser().parsePathString(LOGO_T_PATH).toPath() }
    Canvas(modifier) {
        scale(size.minDimension / 100f, pivot = Offset.Zero) {
            drawRoundRect(tile, topLeft = Offset(4f, 4f), size = Size(92f, 92f), cornerRadius = CornerRadius(22f))
            drawPath(glyph, cut)
            // The SVG strokes its mask 2 units wide with round joins, which
            // opens the cut a little and rounds its corners.
            drawPath(glyph, cut, style = Stroke(width = 2f, join = StrokeJoin.Round))
        }
    }
}

/** The T of logo C in its 100-unit box; res/drawable/ic_launcher_foreground.xml carries the same path. */
private const val LOGO_T_PATH =
    "M18 34 L34 20 L34 27 L78 27 Q81 27 81 30 L81 38 Q81 41 78 41 L58 41 L58 77 Q58 80 55 80 " +
        "L46 80 Q43 80 43 77 L43 41 L34 41 L34 48 Z"
