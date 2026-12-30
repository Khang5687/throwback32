// Throwback32 file, GPL-3.0-or-later; see LICENSE.
@file:OptIn(ExperimentalMaterial3Api::class)

package dev.armbat

import android.text.format.DateUtils
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowRight
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.ThumbUp
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

/**
 * Home while the root module is installed (owner decision Q760), laid out
 * like the Magisk and KernelSU managers: the module's status card with its
 * switch, the installed 32-bit apps it runs, and the crash reports that wait
 * to be sent. "Add game" installs into Android ([RootInstall]).
 * Without the module the shell keeps its own home ([HomeScreen]). [banner]
 * sits above the status card: the app's and the module's update notices.
 */
@Composable
fun RootHomeScreen(
    state: RootModule.State,
    apps: List<RootApps.App>?,
    waiting: List<CrashReport>,
    switching: Boolean,
    message: String,
    onSwitch: (Boolean) -> Unit,
    onAddApk: () -> Unit,
    onOpenApp: (RootApps.App) -> Unit,
    /** Null when the panel has one rate only. */
    onFrameRate: ((RootApps.App) -> Unit)?,
    onWorks: (RootApps.App) -> Unit,
    onOffline: (RootApps.App, Boolean) -> Unit,
    /** Asphalt 8's 60 fps switch ([RootModule.setSixtyFps]). */
    onSixtyFps: (Boolean) -> Unit,
    onOpenReport: (CrashReport) -> Unit,
    onSettings: () -> Unit,
    banner: @Composable () -> Unit = {},
    /** The fix a game's row names, or null. */
    fix: (RootApps.App) -> FoundFix? = { null },
) {
    Scaffold(
        topBar = {
            TopAppBar(
                navigationIcon = { AppMark(Modifier.padding(start = 16.dp, end = 4.dp).size(28.dp)) },
                title = { Text(stringResource(R.string.shell_title), maxLines = 1, overflow = TextOverflow.Ellipsis) },
                actions = {
                    IconButton(onClick = onSettings) {
                        Icon(Icons.Filled.Settings, contentDescription = stringResource(R.string.settings))
                    }
                },
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = onAddApk,
                icon = { Icon(Icons.Filled.Add, contentDescription = null) },
                text = { Text(stringResource(R.string.add_game)) },
            )
        },
    ) { padding ->
        // The last row's buttons scroll clear of the Add button.
        LazyColumn(Modifier.fillMaxSize().padding(padding), contentPadding = PaddingValues(bottom = 96.dp)) {
            item(key = "banner") { banner() }
            item(key = "status") { StatusCard(state, switching, message, onSwitch) }
            item(key = "apps-title") { SectionTitle(stringResource(R.string.root_apps)) }
            when {
                apps == null -> item(key = "apps-loading") {
                    Row(Modifier.fillMaxWidth().padding(24.dp), horizontalArrangement = Arrangement.Center) {
                        CircularProgressIndicator(Modifier.size(24.dp), strokeWidth = 2.dp)
                    }
                }
                apps.isEmpty() -> item(key = "apps-empty") {
                    Text(
                        stringResource(R.string.root_apps_empty),
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp),
                    )
                }
                else -> items(apps, key = { "app:" + it.info.packageName }) { app ->
                    RootAppRow(
                        app,
                        offline = app.info.packageName in state.offline,
                        onOpen = { onOpenApp(app) },
                        onWorks = { onWorks(app) },
                        onFrameRate = onFrameRate?.let { { it(app) } },
                        onOffline = { onOffline(app, it) },
                        sixtyFps = state.sixtyFps == true,
                        onSixtyFps = onSixtyFps,
                        fix = fix(app),
                    )
                }
            }
            if (waiting.isNotEmpty()) {
                item(key = "reports-title") { SectionTitle(stringResource(R.string.root_reports)) }
                items(waiting, key = { "report:" + it.id }) { report -> WaitingReportRow(report) { onOpenReport(report) } }
            }
        }
    }
}

/** The module's card: on or off in this boot, its version, and the switch for the next boot. */
@Composable
private fun StatusCard(state: RootModule.State, switching: Boolean, message: String, onSwitch: (Boolean) -> Unit) {
    val on = state.running
    Card(
        colors = CardDefaults.cardColors(
            containerColor = if (on) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surfaceVariant,
        ),
        modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
    ) {
        Row(Modifier.padding(start = 20.dp, end = 16.dp, top = 16.dp, bottom = 16.dp), verticalAlignment = Alignment.CenterVertically) {
            Icon(
                if (on) Icons.Filled.CheckCircle else Icons.Filled.Info,
                contentDescription = null,
                tint = if (on) MaterialTheme.colorScheme.onPrimaryContainer else MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.size(28.dp),
            )
            Spacer(Modifier.width(16.dp))
            Column(Modifier.weight(1f)) {
                Text(
                    stringResource(if (on) R.string.root_mode_on else R.string.root_mode_off),
                    style = MaterialTheme.typography.titleMedium,
                )
                // Which root tool runs the module: its switch and manager differ (RootTool).
                val tool = state.tool?.label
                Text(
                    stringResource(R.string.root_module_version, state.version, state.versionCode) +
                        (tool?.let { " · $it" } ?: ""),
                    style = MaterialTheme.typography.bodyMedium,
                )
                val note = when {
                    state.onNextBoot && state.tango32On -> R.string.root_tango32_on
                    state.onNextBoot != on -> if (state.onNextBoot) R.string.root_turns_on else R.string.root_turns_off
                    else -> R.string.root_reboot_note
                }
                Text(
                    stringResource(note, tool ?: stringResource(R.string.root_manager_any)),
                    style = MaterialTheme.typography.bodySmall,
                    modifier = Modifier.padding(top = 4.dp),
                )
                if (message.isNotEmpty()) {
                    Text(
                        message,
                        color = MaterialTheme.colorScheme.error,
                        style = MaterialTheme.typography.bodySmall,
                        modifier = Modifier.padding(top = 4.dp),
                    )
                }
            }
            Spacer(Modifier.width(8.dp))
            if (switching) {
                CircularProgressIndicator(Modifier.size(24.dp), strokeWidth = 2.dp)
            } else {
                Switch(checked = state.onNextBoot, onCheckedChange = onSwitch)
            }
        }
    }
}

@Composable
private fun RootAppRow(
    app: RootApps.App,
    offline: Boolean,
    onOpen: () -> Unit,
    onWorks: () -> Unit,
    onFrameRate: (() -> Unit)?,
    onOffline: (Boolean) -> Unit,
    sixtyFps: Boolean,
    onSixtyFps: (Boolean) -> Unit,
    fix: FoundFix?,
) {
    val context = LocalContext.current
    var menuOpen by remember { mutableStateOf(false) }
    var warning by remember { mutableStateOf(false) }
    if (warning) {
        SixtyFpsWarning(
            onTurnOn = {
                warning = false
                onSixtyFps(true)
            },
            onDismiss = { warning = false },
        )
    }
    ListItem(
        modifier = Modifier.clickable(onClick = onOpen),
        leadingContent = { AppIcon(app.info, Modifier.size(48.dp)) },
        headlineContent = { Text(app.info.label, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        supportingContent = {
            Column {
                val crash = app.lastCrash
                if (crash == null) {
                    val mode = if (offline) R.string.root_app_offline else R.string.root_app_ok
                    Text(listOf(app.info.version, stringResource(mode)).filter { it.isNotBlank() }.joinToString(" · "), maxLines = 1)
                } else {
                    Text(
                        stringResource(R.string.root_app_last_crash, relativeTime(crash)),
                        color = MaterialTheme.colorScheme.error,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                fix?.let { Text(stringResource(R.string.fix_row), color = MaterialTheme.colorScheme.primary) }
            }
        },
        trailingContent = {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box {
                    IconButton(onClick = { menuOpen = true }) {
                        Icon(Icons.Filled.MoreVert, contentDescription = stringResource(R.string.more))
                    }
                    DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.works_ask)) },
                            leadingIcon = { Icon(Icons.Filled.ThumbUp, contentDescription = null) },
                            onClick = {
                                menuOpen = false
                                onWorks()
                            },
                        )
                        if (onFrameRate != null) {
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.frame_rate)) },
                                leadingIcon = { Icon(Icons.Filled.Settings, contentDescription = null) },
                                onClick = {
                                    menuOpen = false
                                    onFrameRate()
                                },
                            )
                        }
                        if (app.info.packageName == FpsLimit.PACKAGE) {
                            DropdownMenuItem(
                                text = {
                                    Column {
                                        Text(stringResource(R.string.sixty_fps))
                                        if (sixtyFps && RootTested.tested(context, TestedSetting.SIXTY_FPS, app.info.packageName)) {
                                            TestedNote()
                                            // Nobody saw the box that says it (SixtyFpsWarning).
                                            Text(stringResource(R.string.sixty_fps_slower), style = MaterialTheme.typography.bodySmall)
                                        }
                                    }
                                },
                                leadingIcon = { Checkbox(checked = sixtyFps, onCheckedChange = null) },
                                onClick = {
                                    menuOpen = false
                                    if (sixtyFps) onSixtyFps(false) else warning = true
                                },
                            )
                        }
                        DropdownMenuItem(
                            text = {
                                Column {
                                    Text(stringResource(R.string.offline))
                                    if (offline && RootTested.tested(context, TestedSetting.OFFLINE, app.info.packageName)) {
                                        TestedNote()
                                    }
                                }
                            },
                            leadingIcon = { Checkbox(checked = offline, onCheckedChange = null) },
                            onClick = {
                                menuOpen = false
                                onOffline(!offline)
                            },
                        )
                    }
                }
                FilledTonalButton(onClick = onOpen) {
                    Icon(Icons.Filled.PlayArrow, contentDescription = null, modifier = Modifier.size(18.dp))
                    Spacer(Modifier.width(6.dp))
                    Text(stringResource(R.string.launch))
                }
            }
        },
    )
}

@Composable
private fun WaitingReportRow(report: CrashReport, onOpen: () -> Unit) {
    val kind = ScreenWords(LocalContext.current.resources).kind(report.crash.kind)
    ListItem(
        modifier = Modifier.clickable(onClick = onOpen),
        leadingContent = { GameIcon(report.iconPath, report.game.label, Modifier.size(40.dp)) },
        headlineContent = { Text(report.game.label, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        supportingContent = { Text("$kind · ${relativeTime(report.time)}", maxLines = 1) },
        trailingContent = { Icon(Icons.AutoMirrored.Filled.KeyboardArrowRight, contentDescription = stringResource(R.string.root_review)) },
    )
}

/**
 * The shell's home, at the top, while the module is there but root is not
 * allowed for this app: how to allow it in [tool]'s manager (null: the tool
 * is not known yet), and a button to that manager when one is installed
 * ([onOpenManager] null: no button).
 */
@Composable
fun RootAccessBanner(tool: RootTool?, onOpenManager: (() -> Unit)?) {
    Card(
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer),
        modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
    ) {
        Row(Modifier.padding(start = 20.dp, end = 16.dp, top = 16.dp), verticalAlignment = Alignment.Top) {
            Icon(
                Icons.Filled.Info,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onSecondaryContainer,
                modifier = Modifier.size(24.dp),
            )
            Spacer(Modifier.width(16.dp))
            Text(
                if (tool != null) {
                    stringResource(R.string.root_access_banner, tool.label)
                } else {
                    stringResource(R.string.root_access_banner_any)
                },
                style = MaterialTheme.typography.bodyMedium,
                modifier = Modifier.weight(1f),
            )
        }
        Row(
            Modifier.fillMaxWidth().padding(start = 8.dp, end = 8.dp, bottom = 4.dp, top = 4.dp),
            horizontalArrangement = Arrangement.End,
        ) {
            if (onOpenManager != null) {
                TextButton(onClick = onOpenManager) {
                    Text(
                        if (tool != null) {
                            stringResource(R.string.root_open_manager, tool.label)
                        } else {
                            stringResource(R.string.root_open_manager_any)
                        },
                    )
                }
            }
        }
    }
}

/**
 * An update notice at the top of a home: a newer app ("New version X, tap to
 * get it", both homes) or a newer root module (root home only). The whole
 * card is the button.
 */
@Composable
fun UpdateNotice(text: String, onClick: () -> Unit) {
    Card(
        onClick = onClick,
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.tertiaryContainer),
        modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
    ) {
        Row(Modifier.padding(start = 20.dp, end = 12.dp, top = 16.dp, bottom = 16.dp), verticalAlignment = Alignment.CenterVertically) {
            Icon(
                Icons.Filled.Refresh,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onTertiaryContainer,
                modifier = Modifier.size(24.dp),
            )
            Spacer(Modifier.width(16.dp))
            Text(
                text,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onTertiaryContainer,
                modifier = Modifier.weight(1f),
            )
            Icon(
                Icons.AutoMirrored.Filled.KeyboardArrowRight,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onTertiaryContainer,
            )
        }
    }
}

/** Home says once, in one quiet line, that a new version installed itself; [onNotes] shows what is new. */
@Composable
fun UpdatedLine(version: String, onNotes: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().padding(start = 16.dp, end = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            stringResource(R.string.update_done, version),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.weight(1f),
        )
        TextButton(onClick = onNotes) { Text(stringResource(R.string.update_notes)) }
    }
}

private fun relativeTime(time: Long): String =
    DateUtils.getRelativeTimeSpanString(
        time,
        System.currentTimeMillis(),
        DateUtils.MINUTE_IN_MILLIS,
        DateUtils.FORMAT_ABBREV_RELATIVE,
    ).toString()
