// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.Manifest
import android.content.pm.PackageManager
import android.os.Build
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp

/**
 * "Tell me when this game is fixed": under the thanks for a crash report, and
 * for a Partly or Doesn't work answer. Only a tick asks Android for the
 * notification permission; without it home says it instead.
 */
@Composable
internal fun TellMeBox(packageName: String, label: String, version: String, mode: WorksReport.Mode, had: Int) {
    val context = LocalContext.current
    var ticked by remember(packageName, version, mode) {
        mutableStateOf(FixStore.wished(context, packageName, version, mode))
    }
    var blocked by remember { mutableStateOf(ticked && !FixNotices.allowed(context)) }
    val ask = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) {
        blocked = !FixNotices.allowed(context)
    }
    Row(
        Modifier
            .fillMaxWidth()
            .toggleable(value = ticked, role = Role.Checkbox) { tick ->
                ticked = tick
                if (!tick) {
                    FixStore.unwish(context, packageName, version, mode)
                    blocked = false
                    return@toggleable
                }
                FixStore.wish(context, FixStore.Wish(packageName, label, version, mode, had))
                FixCheck.sync(context.applicationContext)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
                    context.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
                ) {
                    ask.launch(Manifest.permission.POST_NOTIFICATIONS)
                } else {
                    blocked = !FixNotices.allowed(context)
                }
            }
            .padding(vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Checkbox(checked = ticked, onCheckedChange = null)
        Spacer(Modifier.size(12.dp))
        Column {
            Text(stringResource(R.string.fix_tell_me), style = MaterialTheme.typography.bodyLarge)
            Text(
                stringResource(if (blocked) R.string.fix_tell_blocked else R.string.fix_tell_detail),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

/** A fix on home or on a game's page: the line, the entry's tip, at most one action, and a close. */
@Composable
internal fun FixNote(
    text: String,
    found: FoundFix,
    action: String?,
    onAction: () -> Unit,
    onClose: () -> Unit,
) {
    val context = LocalContext.current
    Card(
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer),
        modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
    ) {
        Row(Modifier.padding(start = 20.dp, end = 4.dp, top = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f).padding(vertical = 8.dp)) {
                Text(text, style = MaterialTheme.typography.bodyLarge)
                FixNotices.tip(context, found.fix)?.let {
                    Text(it, style = MaterialTheme.typography.bodySmall, modifier = Modifier.padding(top = 4.dp))
                }
            }
            IconButton(onClick = onClose) {
                Icon(Icons.Filled.Close, contentDescription = stringResource(R.string.close))
            }
        }
        if (action != null) {
            Row(Modifier.fillMaxWidth().padding(horizontal = 8.dp), horizontalArrangement = Arrangement.End) {
                TextButton(onClick = onAction) { Text(action) }
            }
        }
    }
}
