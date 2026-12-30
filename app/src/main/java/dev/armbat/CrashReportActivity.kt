// Throwback32 file, GPL-3.0-or-later; see LICENSE.
@file:OptIn(ExperimentalMaterial3Api::class)

package dev.armbat

import android.content.ClipData
import android.content.ClipboardManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.res.Resources
import android.graphics.BitmapFactory
import android.net.Uri
import android.os.Bundle
import android.text.format.DateUtils
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Share
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedIconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.core.content.FileProvider
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.util.Locale

/**
 * The review of one crash report, and the thanks once it is sent: what the
 * crash notification opens.
 *
 * It runs in ":report", the watcher's process, so it never shares a process
 * (or a theme) with a guest, and in its own task, so finishing it lands the
 * user wherever they were, not in the shell.
 */
class CrashReportActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.auto(android.graphics.Color.TRANSPARENT, android.graphics.Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.auto(android.graphics.Color.TRANSPARENT, android.graphics.Color.TRANSPARENT),
        )
        val id = intent.getStringExtra(EXTRA_ID).orEmpty()
        val stored = CrashReports.load(this, id)
        if (stored == null) {
            finish()
            return
        }
        CrashReports.cancelNotification(this, id)
        setContent {
            AppTheme {
                var report by remember { mutableStateOf(stored) }
                var note by rememberSaveable { mutableStateOf(stored.note) }
                var sending by remember { mutableStateOf(false) }
                var error by remember { mutableStateOf("") }
                val scope = rememberCoroutineScope()

                // The note goes through the same redaction as the log before
                // it is kept or leaves the phone in any of the three ways.
                fun withNote(): CrashReport = report.copy(note = CrashRedaction.line(note.trim())).also {
                    if (it.note != report.note) {
                        CrashReports.save(this, it)
                        report = it
                    }
                }

                if (report.sent == null) {
                    CrashReviewScreen(
                        report = report,
                        note = note,
                        onNote = { note = it.take(NOTE_MAX) },
                        canSend = CrashReports.canSend,
                        sending = sending,
                        error = error,
                        onSend = {
                            val ready = withNote()
                            sending = true
                            error = ""
                            scope.launch {
                                val result = withContext(Dispatchers.IO) { CrashReports.send(this@CrashReportActivity, ready) }
                                sending = false
                                result.onSuccess { report = it }
                                    .onFailure { error = getString(R.string.crash_send_failed, it.message ?: it.javaClass.simpleName) }
                            }
                        },
                        onGitHub = { openUrl(GitHubIssue.url(withNote())) },
                        onShare = { share(withNote()) },
                        onKnownIssues = { url -> openUrl(url) },
                        onClose = { finish() },
                    )
                } else {
                    CrashSentScreen(
                        report = report,
                        onCopy = { copyId(report.id) },
                        onTrack = { url -> openUrl(url) },
                        onDone = { finish() },
                        tellMe = {
                            val game = report.game
                            val mode = remember { FixNotices.modeOf(this, game.packageName) }
                            // Had: what it crashed with, so only a later fix is told of.
                            val had = if (mode == WorksReport.Mode.APP) report.app.versionCode else FixStore.module(this)
                            TellMeBox(game.packageName, game.label, game.version, mode, had)
                        },
                    )
                }
            }
        }
    }

    private fun openUrl(url: String) {
        runCatching {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        }
    }

    /** The summary as text and the whole report as a file, to any app that takes them. */
    private fun share(report: CrashReport) {
        val file = CrashReports.textFile(this, report.id)
        val uri = FileProvider.getUriForFile(this, "${BuildConfig.APPLICATION_ID}.files", file)
        val send = Intent(Intent.ACTION_SEND)
            .setType("text/plain")
            .putExtra(Intent.EXTRA_SUBJECT, GitHubIssue.title(report))
            .putExtra(Intent.EXTRA_TEXT, report.contents().filter { it.key != "log" }.joinToString("\n") { "${it.label}: ${it.value}" })
            .putExtra(Intent.EXTRA_STREAM, uri)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        send.clipData = ClipData.newRawUri(file.name, uri)
        runCatching { startActivity(Intent.createChooser(send, getString(R.string.crash_share))) }
    }

    private fun copyId(id: String) {
        getSystemService(ClipboardManager::class.java)
            ?.setPrimaryClip(ClipData.newPlainText(getString(R.string.crash_report_id), "#$id"))
    }

    companion object {
        private const val EXTRA_ID = "report"

        /** The note's length cap: a sentence or two is what helps. */
        private const val NOTE_MAX = 500

        fun intent(context: Context, id: String): Intent = Intent()
            .setComponent(ComponentName(context, CrashReportActivity::class.java))
            .putExtra(EXTRA_ID, id)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
    }
}

@Composable
internal fun GameIcon(path: String?, label: String, modifier: Modifier = Modifier) {
    val icon by produceState<ImageBitmap?>(null, path) {
        value = withContext(Dispatchers.IO) {
            path?.let { runCatching { BitmapFactory.decodeFile(it) }.getOrNull() }?.asImageBitmap()
        }
    }
    val current = icon
    if (current != null) {
        Image(current, contentDescription = null, contentScale = ContentScale.Fit, modifier = modifier)
    } else {
        Box(
            modifier.clip(RoundedCornerShape(12.dp)).background(MaterialTheme.colorScheme.secondaryContainer),
            contentAlignment = Alignment.Center,
        ) {
            Text(
                label.take(1).uppercase(Locale.getDefault()),
                color = MaterialTheme.colorScheme.onSecondaryContainer,
                style = MaterialTheme.typography.titleLarge,
            )
        }
    }
}

/** The game the report is about: its icon, name, package and version. */
@Composable
private fun GameHeader(report: CrashReport) {
    Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
        GameIcon(report.iconPath, report.game.label, Modifier.size(56.dp))
        Spacer(Modifier.width(16.dp))
        Column {
            Text(report.game.label, style = MaterialTheme.typography.titleLarge)
            Text(
                "${report.game.packageName} · ${report.game.version}",
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

/**
 * What the server knows about this crash: how many others sent it, and the
 * GitHub issue it belongs to. Only drawn when the server said something.
 */
@Composable
private fun ServerNote(report: CrashReport, onOpen: (String) -> Unit) {
    val sent = report.sent ?: return
    val others = sent.others?.takeIf { it > 0 }
    val known = sent.known
    if (others == null && known == null) {
        return
    }
    Card(
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer),
        modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
    ) {
        Column(Modifier.padding(16.dp)) {
            if (others != null) {
                Text(pluralStringResource(R.plurals.crash_others, others, others), style = MaterialTheme.typography.bodyLarge)
            }
            if (known != null) {
                Text(
                    stringResource(R.string.crash_known_issues),
                    color = MaterialTheme.colorScheme.primary,
                    style = MaterialTheme.typography.labelLarge,
                    modifier = Modifier.padding(top = 6.dp).clickable { onOpen(known.url) },
                )
            }
        }
    }
}

/** The row that opens and closes what is under it: this review's contents, the works sheet's log. */
@Composable
internal fun ExpandRow(text: String, expanded: Boolean, onClick: () -> Unit, modifier: Modifier = Modifier) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onClick).then(modifier).padding(vertical = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(text, style = MaterialTheme.typography.bodyLarge, modifier = Modifier.weight(1f))
        Icon(
            if (expanded) Icons.Filled.KeyboardArrowUp else Icons.Filled.KeyboardArrowDown,
            contentDescription = null,
        )
    }
}

@Composable
internal fun CrashReviewScreen(
    report: CrashReport,
    note: String,
    onNote: (String) -> Unit,
    canSend: Boolean,
    sending: Boolean,
    error: String,
    onSend: () -> Unit,
    onGitHub: () -> Unit,
    onShare: () -> Unit,
    onKnownIssues: (String) -> Unit,
    onClose: () -> Unit,
    expandedAtStart: Boolean = false,
) {
    var expanded by rememberSaveable { mutableStateOf(expandedAtStart) }
    val context = LocalContext.current
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(stringResource(R.string.crash_title)) },
                navigationIcon = {
                    IconButton(onClick = onClose) {
                        Icon(Icons.Filled.Close, contentDescription = stringResource(R.string.close))
                    }
                },
            )
        },
        bottomBar = {
            Surface(tonalElevation = 2.dp) {
                Column(Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp)) {
                    if (error.isNotEmpty()) {
                        Text(
                            error,
                            color = MaterialTheme.colorScheme.error,
                            style = MaterialTheme.typography.bodyMedium,
                            modifier = Modifier.padding(bottom = 8.dp),
                        )
                    }
                    // A build without a report server (the preview) has no
                    // Send at all: GitHub and Share are the ways out, and
                    // GitHub takes the main button's place.
                    if (canSend) {
                        Button(onClick = onSend, enabled = !sending, modifier = Modifier.fillMaxWidth()) {
                            if (sending) {
                                CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                                Spacer(Modifier.width(8.dp))
                            }
                            Text(stringResource(if (sending) R.string.crash_sending else R.string.crash_send))
                        }
                        Spacer(Modifier.height(8.dp))
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                        if (canSend) {
                            OutlinedButton(onClick = onGitHub, modifier = Modifier.weight(1f)) {
                                Text(stringResource(R.string.crash_github))
                            }
                        } else {
                            Button(onClick = onGitHub, modifier = Modifier.weight(1f)) {
                                Text(stringResource(R.string.crash_github))
                            }
                        }
                        OutlinedIconButton(onClick = onShare) {
                            Icon(Icons.Filled.Share, contentDescription = stringResource(R.string.crash_share))
                        }
                    }
                    Text(
                        stringResource(R.string.crash_github_hint),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        textAlign = TextAlign.Center,
                        modifier = Modifier.fillMaxWidth().padding(top = 4.dp),
                    )
                }
            }
        },
    ) { padding ->
        Column(Modifier.fillMaxSize().padding(padding).verticalScroll(rememberScrollState())) {
            GameHeader(report)
            HorizontalDivider()
            Text(
                stringResource(if (report.crash.inService) R.string.crash_headline_service else R.string.crash_headline),
                style = MaterialTheme.typography.titleMedium,
                modifier = Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp),
            )
            Text(
                whenLine(context, report),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 2.dp),
            )
            ServerNote(report, onKnownIssues)
            Row(
                Modifier.padding(start = 16.dp, end = 16.dp, top = 16.dp, bottom = 4.dp),
                verticalAlignment = Alignment.Bottom,
            ) {
                Text(
                    stringResource(R.string.crash_note_label),
                    style = MaterialTheme.typography.titleSmall,
                    color = MaterialTheme.colorScheme.primary,
                )
                Spacer(Modifier.width(8.dp))
                Text(
                    stringResource(R.string.crash_note_optional),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            OutlinedTextField(
                value = note,
                onValueChange = onNote,
                placeholder = { Text(stringResource(R.string.crash_note_hint)) },
                minLines = 3,
                modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp),
            )
            Spacer(Modifier.height(16.dp))
            HorizontalDivider(Modifier.padding(horizontal = 16.dp))
            ExpandRow(stringResource(R.string.crash_contents), expanded, { expanded = !expanded }, Modifier.padding(horizontal = 16.dp))
            AnimatedVisibility(expanded) {
                Column(Modifier.padding(horizontal = 16.dp)) {
                    // One row per item the report carries; the JSON that is
                    // sent has these sections and no others (CrashReport.contents).
                    for (item in report.contents(ScreenWords(context.resources))) {
                        Row(Modifier.fillMaxWidth().padding(vertical = 6.dp)) {
                            Text(
                                stringResource(contentLabel(item.key)),
                                style = MaterialTheme.typography.bodyMedium,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                modifier = Modifier.width(136.dp),
                            )
                            Text(
                                if (item.key == "note" && note.isNotBlank()) note.trim() else item.value,
                                style = MaterialTheme.typography.bodyMedium,
                            )
                        }
                    }
                }
            }
            Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
                Icon(
                    Icons.Filled.Lock,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.size(18.dp),
                )
                Spacer(Modifier.width(8.dp))
                Text(
                    stringResource(R.string.crash_private),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
    }
}

@Composable
internal fun CrashSentScreen(
    report: CrashReport,
    onCopy: () -> Unit,
    onTrack: (String) -> Unit,
    onDone: () -> Unit,
    /** The "Tell me when this game is fixed" box, under the thanks. */
    tellMe: @Composable () -> Unit = {},
) {
    val known = report.sent?.known
    Scaffold(
        bottomBar = {
            Surface(tonalElevation = 2.dp) {
                Button(onClick = onDone, modifier = Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp)) {
                    Text(stringResource(R.string.crash_done))
                }
            }
        },
    ) { padding ->
        Column(Modifier.fillMaxSize().padding(padding).verticalScroll(rememberScrollState())) {
            Spacer(Modifier.height(8.dp))
            GameHeader(report)
            HorizontalDivider()
            Column(
                Modifier.fillMaxWidth().padding(24.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Spacer(Modifier.height(24.dp))
                Icon(
                    Icons.Filled.CheckCircle,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(72.dp),
                )
                Spacer(Modifier.height(16.dp))
                Text(stringResource(R.string.crash_thanks), style = MaterialTheme.typography.headlineMedium)
                Spacer(Modifier.height(4.dp))
                val sentLine = stringResource(R.string.crash_sent, "#${report.id}")
                val idAt = sentLine.indexOf("#${report.id}")
                Text(
                    buildAnnotatedString {
                        if (idAt < 0) {
                            append(sentLine)
                        } else {
                            append(sentLine.substring(0, idAt))
                            withStyle(SpanStyle(color = MaterialTheme.colorScheme.primary, fontWeight = FontWeight.Bold)) {
                                append("#${report.id}")
                            }
                            append(sentLine.substring(idAt + report.id.length + 1))
                        }
                    },
                    style = MaterialTheme.typography.titleMedium,
                )
                Spacer(Modifier.height(12.dp))
                Text(
                    stringResource(R.string.crash_sent_detail),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    textAlign = TextAlign.Center,
                )
                Spacer(Modifier.height(12.dp))
                tellMe()
            }
            if (known != null) {
                Card(
                    colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer),
                    modifier = Modifier.fillMaxWidth().padding(horizontal = 24.dp),
                ) {
                    Column(Modifier.padding(16.dp)) {
                        Text(
                            stringResource(R.string.crash_known_issue),
                            style = MaterialTheme.typography.labelMedium,
                            color = MaterialTheme.colorScheme.onSecondaryContainer,
                        )
                        Text(
                            "#${known.number} ${known.title}",
                            style = MaterialTheme.typography.bodyLarge,
                            modifier = Modifier.padding(top = 4.dp),
                        )
                        val detail = listOfNotNull(
                            report.sent.others?.takeIf { it > 0 }?.let { pluralStringResource(R.plurals.crash_others, it, it) },
                            known.status.ifEmpty { null },
                        ).joinToString(" · ")
                        if (detail.isNotEmpty()) {
                            Text(
                                detail,
                                style = MaterialTheme.typography.bodyMedium,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                modifier = Modifier.padding(top = 4.dp),
                            )
                        }
                    }
                }
            } else {
                report.sent?.others?.takeIf { it > 0 }?.let { others ->
                    Text(
                        pluralStringResource(R.plurals.crash_others, others, others),
                        style = MaterialTheme.typography.bodyMedium,
                        textAlign = TextAlign.Center,
                        modifier = Modifier.fillMaxWidth().padding(horizontal = 24.dp),
                    )
                }
            }
            Column(Modifier.padding(24.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                OutlinedButton(onClick = onCopy, modifier = Modifier.fillMaxWidth()) {
                    Text(stringResource(R.string.crash_copy_id))
                }
                if (known != null) {
                    OutlinedButton(onClick = { onTrack(known.url) }, modifier = Modifier.fillMaxWidth()) {
                        Text(stringResource(R.string.crash_track))
                    }
                }
            }
        }
    }
}

/** "Today 12:41 · after 6 min of play", in the phone's own date words. */
private fun whenLine(context: Context, report: CrashReport): String {
    val time = DateUtils.getRelativeTimeSpanString(
        report.time,
        System.currentTimeMillis(),
        DateUtils.DAY_IN_MILLIS,
        0,
    ).toString() + ", " + DateUtils.formatDateTime(context, report.time, DateUtils.FORMAT_SHOW_TIME)
    val minutes = report.playMinutes()
    return if (minutes > 0) {
        context.resources.getQuantityString(R.plurals.crash_play_time, minutes.toInt(), time, minutes.toInt())
    } else {
        time
    }
}

/** The review screen's words for [CrashReport.contents], in the player's language. */
internal class ScreenWords(private val resources: Resources) : CrashWords {
    override fun pageSize(bytes: Long) = resources.getString(R.string.crash_value_page_size, bytes)
    override fun kind(kind: CrashKind) = resources.getString(
        when (kind) {
            CrashKind.JAVA -> R.string.crash_value_kind_java
            CrashKind.NATIVE -> R.string.crash_value_kind_native
            CrashKind.ABORT -> R.string.crash_value_kind_abort
            CrashKind.ANR -> R.string.crash_value_kind_anr
            CrashKind.MEMORY -> R.string.crash_value_kind_memory
        },
    )
    override fun signal(number: Int) = resources.getString(R.string.crash_value_signal, number)
    override fun platform(reason: String) = resources.getString(R.string.crash_value_platform, reason)
    override fun serviceProcess(name: String) = resources.getString(R.string.crash_value_process, name)
    override fun playedFor(stamp: String, minutes: Long) =
        resources.getQuantityString(R.plurals.crash_play_time, minutes.toInt(), stamp, minutes.toInt())
    override fun frames(count: Int, registers: Boolean): String {
        val lines = resources.getQuantityString(R.plurals.crash_value_lines, count, count)
        return if (registers) resources.getString(R.string.crash_value_registers, lines) else lines
    }
    override fun log(count: Int) = resources.getQuantityString(R.plurals.crash_value_last_lines, count, count)
    override val none: String get() = resources.getString(R.string.crash_value_none)
}

/** The review screen's name for each item of [CrashReport.contents]. */
private fun contentLabel(key: String): Int = when (key) {
    "game" -> R.string.crash_item_game
    "app" -> R.string.crash_item_app
    "phone" -> R.string.crash_item_phone
    "android" -> R.string.crash_item_android
    "crash" -> R.string.crash_item_crash
    "point" -> R.string.crash_item_point
    "when" -> R.string.crash_item_when
    "frames" -> R.string.crash_item_frames
    "log" -> R.string.crash_item_log
    else -> R.string.crash_item_note
}
