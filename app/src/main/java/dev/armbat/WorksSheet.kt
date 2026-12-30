// Throwback32 file, GPL-3.0-or-later; see LICENSE.
@file:OptIn(ExperimentalMaterial3Api::class)

package dev.armbat

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.SegmentedButton
import androidx.compose.material3.SegmentedButtonDefaults
import androidx.compose.material3.SingleChoiceSegmentedButtonRow
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** The game a works answer is about, and how it ran. */
data class WorksTarget(val app: ApkInfo, val mode: WorksReport.Mode)

/**
 * "Does this game work?": Works / Partly / Doesn't work, an optional private
 * note, Send. With the last two the player may add the log of the game's last
 * run, and read it first. Opened from a game's page in the container and from
 * each 32-bit app row of the root mode home.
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
    var addLog by rememberSaveable { mutableStateOf(false) }
    var readLog by rememberSaveable { mutableStateOf(false) }
    var logRefused by rememberSaveable { mutableStateOf(false) }
    // Read once, so the lines on the sheet are the lines that are sent; null until then.
    var log by remember { mutableStateOf<List<String>?>(null) }
    val context = LocalContext.current
    val asksLog = WorksReport.canSend && verdict != null && verdict != WorksReport.Verdict.WORKS

    LaunchedEffect(asksLog) {
        if (asksLog && log == null) {
            log = withContext(Dispatchers.IO) { WorksLog.read(context.applicationContext, target) }
        }
    }

    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheet) {
        Column(
            Modifier
                .fillMaxWidth()
                .verticalScroll(rememberScrollState())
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
                if (verdict != WorksReport.Verdict.WORKS) {
                    Spacer(Modifier.height(8.dp))
                    val had = if (target.mode == WorksReport.Mode.APP) BuildConfig.VERSION_CODE else FixStore.module(context)
                    TellMeBox(target.app.packageName, target.app.label, target.app.version, target.mode, had)
                }
                if (logRefused) {
                    Spacer(Modifier.height(8.dp))
                    Text(
                        stringResource(R.string.works_log_refused),
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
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
            log?.takeIf { asksLog }?.let { lines ->
                Spacer(Modifier.height(8.dp))
                if (lines.isEmpty()) {
                    Text(
                        stringResource(R.string.works_log_none),
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                } else {
                    AddLog(lines, addLog, { addLog = it }, readLog, { readLog = !readLog }, enabled = !sending)
                }
            }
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
                                    WorksReport.send(
                                        WorksReport.of(game, choice, target.mode, note, WorksReport.installId(context), log.orEmpty(), addLog),
                                    )
                                }
                            }
                            sending = false
                            result.onSuccess {
                                FixNotices.answered(context, target.app.packageName, target.app.version, target.mode)
                                logRefused = asksLog && addLog && !log.isNullOrEmpty() && it.log.isEmpty()
                                sent = true
                            }.onFailure { error = context.getString(R.string.works_failed, it.message ?: it.javaClass.simpleName) }
                        }
                    },
                    // A ticked log that is still being read (the screen was turned) is waited for.
                    enabled = verdict != null && !sending && WorksReport.canSend && !(asksLog && addLog && log == null),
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

/** The "Add the log" box, what it sends, and the log itself to read before it goes. */
@Composable
internal fun AddLog(
    lines: List<String>,
    checked: Boolean,
    onChecked: (Boolean) -> Unit,
    expanded: Boolean,
    onExpand: () -> Unit,
    enabled: Boolean,
) {
    Column {
        Row(
            Modifier
                .fillMaxWidth()
                .toggleable(value = checked, enabled = enabled, role = Role.Checkbox, onValueChange = onChecked)
                .padding(vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Checkbox(checked = checked, onCheckedChange = null, enabled = enabled)
            Spacer(Modifier.size(12.dp))
            Text(stringResource(R.string.works_log), style = MaterialTheme.typography.bodyLarge)
        }
        Text(
            stringResource(R.string.works_log_privacy),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        ExpandRow(stringResource(R.string.works_log_read), expanded, onExpand)
        AnimatedVisibility(expanded) {
            Surface(
                color = MaterialTheme.colorScheme.surfaceContainerHighest,
                shape = MaterialTheme.shapes.small,
                modifier = Modifier.fillMaxWidth(),
            ) {
                LazyColumn(Modifier.heightIn(max = 240.dp).padding(12.dp)) {
                    items(lines) { line ->
                        Text(line, style = MaterialTheme.typography.bodySmall, fontFamily = FontFamily.Monospace)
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
