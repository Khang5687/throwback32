// Throwback32 file, GPL-3.0-or-later; see LICENSE.
@file:OptIn(ExperimentalMaterial3Api::class)

package dev.armbat

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.SegmentedButton
import androidx.compose.material3.SegmentedButtonDefaults
import androidx.compose.material3.SingleChoiceSegmentedButtonRow
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** The game a works answer is about, and how it ran. */
data class WorksTarget(val app: ApkInfo, val mode: WorksReport.Mode)

/**
 * "Does this game work?": Works / Partly / Doesn't work, an optional private
 * note, Send. Opened from a game's page in the container and from each
 * 32-bit app row of the root mode home.
 */
@Composable
fun WorksSheet(target: WorksTarget, onDismiss: () -> Unit) {
    val sheet = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    val scope = rememberCoroutineScope()
    var verdict by rememberSaveable { mutableStateOf<WorksReport.Verdict?>(null) }
    var note by rememberSaveable { mutableStateOf("") }
    var sending by rememberSaveable { mutableStateOf(false) }
    var sent by rememberSaveable { mutableStateOf(false) }
    var error by rememberSaveable { mutableStateOf("") }
    val context = LocalContext.current

    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheet) {
        Column(
            Modifier
                .fillMaxWidth()
                .navigationBarsPadding()
                .padding(start = 24.dp, end = 24.dp, bottom = 16.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                AppIcon(target.app, Modifier.size(40.dp))
                Spacer(Modifier.size(16.dp))
                Column(Modifier.weight(1f)) {
                    Text(
                        stringResource(R.string.works_title, target.app.label),
                        style = MaterialTheme.typography.titleLarge,
                        maxLines = 2,
                    )
                    if (target.app.version.isNotBlank()) {
                        Text(
                            target.app.version,
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                        )
                    }
                }
            }
            Spacer(Modifier.height(20.dp))
            if (sent) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Icon(Icons.Filled.CheckCircle, contentDescription = null, tint = MaterialTheme.colorScheme.primary)
                    Spacer(Modifier.size(12.dp))
                    Text(stringResource(R.string.works_sent), style = MaterialTheme.typography.bodyLarge)
                }
                Spacer(Modifier.height(16.dp))
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
                    Button(onClick = { scope.launch { sheet.hide() }.invokeOnCompletion { onDismiss() } }) {
                        Text(stringResource(R.string.crash_done))
                    }
                }
                return@Column
            }
            val verdicts = WorksReport.Verdict.entries
            // All segments as tall as the tallest: a label that wraps keeps the row even.
            SingleChoiceSegmentedButtonRow(Modifier.fillMaxWidth().height(IntrinsicSize.Min)) {
                verdicts.forEachIndexed { index, choice ->
                    SegmentedButton(
                        selected = verdict == choice,
                        onClick = { verdict = choice },
                        shape = SegmentedButtonDefaults.itemShape(index, verdicts.size),
                        modifier = Modifier.fillMaxHeight(),
                        enabled = !sending,
                        // No check mark: the filled segment shows the pick, and "Doesn't work" needs the room.
                        icon = {},
                    ) {
                        Text(verdictLabel(choice), maxLines = 2, textAlign = TextAlign.Center)
                    }
                }
            }
            Spacer(Modifier.height(16.dp))
            OutlinedTextField(
                value = note,
                onValueChange = { note = it.take(WorksReport.NOTE_MAX) },
                label = { Text(stringResource(R.string.works_note)) },
                supportingText = { Text("${note.length} / ${WorksReport.NOTE_MAX}") },
                enabled = !sending,
                minLines = 2,
                modifier = Modifier.fillMaxWidth(),
            )
            Spacer(Modifier.height(8.dp))
            Text(
                stringResource(if (WorksReport.canSend) R.string.works_privacy else R.string.works_no_server),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            if (error.isNotEmpty()) {
                Spacer(Modifier.height(8.dp))
                Text(error, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.error)
            }
            Spacer(Modifier.height(16.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End, verticalAlignment = Alignment.CenterVertically) {
                TextButton(onClick = onDismiss, enabled = !sending) { Text(stringResource(R.string.cancel)) }
                Spacer(Modifier.size(8.dp))
                Button(
                    onClick = {
                        val choice = verdict ?: return@Button
                        val game = WorksReport.Game(target.app.packageName, target.app.label, target.app.version)
                        sending = true
                        error = ""
                        scope.launch {
                            val result = withContext(Dispatchers.IO) {
                                GuestOffline.ourselves {
                                    WorksReport.send(WorksReport.of(game, choice, target.mode, note, WorksReport.installId(context)))
                                }
                            }
                            sending = false
                            result.onSuccess { sent = true }
                                .onFailure { error = context.getString(R.string.works_failed, it.message ?: it.javaClass.simpleName) }
                        }
                    },
                    enabled = verdict != null && !sending && WorksReport.canSend,
                ) {
                    if (sending) {
                        CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                    } else {
                        Text(stringResource(R.string.works_send))
                    }
                }
            }
        }
    }
}

@Composable
private fun verdictLabel(verdict: WorksReport.Verdict): String = stringResource(
    when (verdict) {
        WorksReport.Verdict.WORKS -> R.string.works_works
        WorksReport.Verdict.PARTLY -> R.string.works_partly
        WorksReport.Verdict.BROKEN -> R.string.works_broken
    },
)
