// Modified for Throwback32: Material 3 (AppTheme) colours, type and progress indicator; logo C when the archive has no icon.
package dev.armbat

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

/** The stages a guest goes through before its first frame is on screen. */
enum class LaunchStage {
    PREPARE,
    DEX,
    DEX_READ,
    DEX_REWRITE,
    DEX_WRITE,
    NATIVE,
    RESOURCES,
    SURFACE,
    ACTIVITY,
    READY,
}

/**
 * The wait between a tap and the guest's first frame: the game's icon and
 * name, a spinner, and a line that says what the worker thread is doing in
 * words a user can read. Nothing else moves.
 */
@Composable
fun LaunchScreen(app: ApkInfo?, stage: LaunchStage, modifier: Modifier = Modifier) {
    Box(
        modifier = modifier.fillMaxSize().background(MaterialTheme.colorScheme.background),
        contentAlignment = Alignment.Center,
    ) {
        Column(
            modifier = Modifier.widthIn(max = 320.dp).padding(horizontal = 24.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            if (app != null) {
                AppIcon(app, Modifier.size(72.dp))
            } else {
                AppMark(Modifier.size(72.dp), cut = MaterialTheme.colorScheme.background)
            }
            Spacer(Modifier.height(18.dp))
            Text(
                app?.label ?: stringResource(R.string.app_name),
                color = MaterialTheme.colorScheme.onBackground,
                style = MaterialTheme.typography.titleLarge,
                textAlign = TextAlign.Center,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Spacer(Modifier.height(20.dp))
            Row(verticalAlignment = Alignment.CenterVertically) {
                CircularProgressIndicator(Modifier.size(24.dp), strokeWidth = 3.dp)
                Spacer(Modifier.width(12.dp))
                Text(
                    stringResource(statusOf(stage)),
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    style = MaterialTheme.typography.bodyMedium,
                )
            }
        }
    }
}

private fun statusOf(stage: LaunchStage): Int = when (stage) {
    LaunchStage.PREPARE, LaunchStage.DEX -> R.string.launch_preparing
    LaunchStage.DEX_READ -> R.string.launch_dex_read
    LaunchStage.DEX_REWRITE -> R.string.launch_dex_rewrite
    LaunchStage.DEX_WRITE -> R.string.launch_dex_write
    LaunchStage.NATIVE -> R.string.launch_native
    LaunchStage.RESOURCES -> R.string.launch_resources
    LaunchStage.SURFACE, LaunchStage.ACTIVITY, LaunchStage.READY -> R.string.launch_starting
}
