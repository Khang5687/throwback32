// Modified for Throwback32: the launch error text carries the test tag armbat-launch-error, so a view dump (tools/phone/app-sweep.sh) can read it; the details screen offers the game's frame rate; a game whose copy is not in the library yet says so (GameNote).
// Also: the shell is Material 3 (AppTheme): home is a plain list of the imported games with a Play button, settings a standard list with radio dialogs (crash reports among them), About carries the credits; the Holo launcher (wallpaper, pages, dock, soft keys) is gone. Home's title is the product name on one line, the Add button steps aside while the list moves down, and rows that share a label also show their package name. Home takes a banner above the list (the root module's "allow root" card, the update card); Settings has a Theme row (system, light, dark) and a "Check for updates" switch (the once-a-day launch check); a game's page has a "Does this game work?" button (WorksSheet) and a "Clear saved translations" row with their size (SavedTranslations), greyed out while the game starts or when nothing is saved.
// Also: a game that is alive is marked in the list with Resume and Close, a tap on its row resumes it (a long press opens its details), and its details offer Close instead of Delete.
// Also: the details screen of a game made for a small screen has a "Sharp picture" switch (GuestScreen).
// Also: a switch of the details screen that is on because the game was tested with it says so (TestedNote).
@file:OptIn(ExperimentalMaterial3Api::class, ExperimentalFoundationApi::class)

package dev.armbat

import android.graphics.BitmapFactory
import androidx.annotation.StringRes
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.ThumbUp
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TextField
import androidx.compose.material3.TextFieldDefaults
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.input.nestedscroll.NestedScrollConnection
import androidx.compose.ui.input.nestedscroll.NestedScrollSource
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.util.Locale

/**
 * Test tag of the text that shows why a launch failed. MainActivity exposes
 * test tags as view ids, so a uiautomator dump names it and the phone sweep
 * reports the failure instead of counting the picker as the guest running.
 */
const val LAUNCH_ERROR_TAG = "armbat-launch-error"

@Composable
internal fun AppIcon(app: ApkInfo, modifier: Modifier = Modifier) {
    val icon = rememberApkIcon(app)
    Box(modifier, contentAlignment = Alignment.Center) {
        if (icon != null) {
            Image(
                bitmap = icon,
                contentDescription = null,
                contentScale = ContentScale.Fit,
                modifier = Modifier.fillMaxSize(),
            )
        } else {
            // An archive without a readable icon still gets a tile of the
            // same size, so the list keeps its column.
            Box(
                Modifier
                    .fillMaxSize()
                    .clip(RoundedCornerShape(12.dp))
                    .background(MaterialTheme.colorScheme.secondaryContainer),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    app.label.take(1).uppercase(Locale.getDefault()),
                    color = MaterialTheme.colorScheme.onSecondaryContainer,
                    style = MaterialTheme.typography.titleLarge,
                )
            }
        }
    }
}

@Composable
fun rememberApkIcon(app: ApkInfo): ImageBitmap? {
    val bitmap by produceState<ImageBitmap?>(null, app.iconPath) {
        value = withContext(Dispatchers.IO) {
            app.iconPath
                ?.let { path -> runCatching { BitmapFactory.decodeFile(path) }.getOrNull() }
                ?.asImageBitmap()
        }
    }
    return bitmap
}

/** The top bar of a screen below home: a back arrow and the screen's title. */
@Composable
private fun SubScreenBar(title: String, onBack: () -> Unit) {
    TopAppBar(
        title = { Text(title) },
        navigationIcon = {
            IconButton(onClick = onBack) {
                Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = stringResource(R.string.back))
            }
        },
    )
}

/**
 * The library: one row per imported game with its icon, its name and a Play
 * button; a tap elsewhere on the row opens its details. Search lives in the
 * top bar and filters as it is typed, Add game imports an APK.
 *
 * The container stays a light helper (owner decision Q700): this list and
 * Settings are all it shows, no game manager around them.
 */
@Composable
fun HomeScreen(
    apps: List<ApkInfo>,
    query: String,
    onQueryChange: (String) -> Unit,
    running: String?,
    /** The game that is alive behind the library, by its path: its row offers [onLaunch] as Resume, and [onClose]. */
    alive: String?,
    onClose: () -> Unit,
    busy: Boolean,
    message: String,
    onLaunch: (ApkInfo) -> Unit,
    onDetails: (ApkInfo) -> Unit,
    onAddApk: () -> Unit,
    onSettings: () -> Unit,
    /** Above the list: the root mode banner when the module is there but root is not allowed, and the update card. */
    banner: @Composable () -> Unit = {},
    /** The fix a game's row names, or null. */
    fix: (ApkInfo) -> FoundFix? = { null },
) {
    var searching by rememberSaveable { mutableStateOf(query.isNotEmpty()) }
    val searchFocus = remember { FocusRequester() }
    val listState = rememberLazyListState()
    // The Add button floats over the list's right edge, where every row's
    // Play button is: it steps aside while the list is moved down and comes
    // back on a move up, and always at the end, where the list's bottom
    // padding clears the last row.
    var addShown by rememberSaveable { mutableStateOf(true) }
    val hideOnScroll = remember {
        object : NestedScrollConnection {
            override fun onPreScroll(available: Offset, source: NestedScrollSource): Offset {
                if (available.y < -1f) addShown = false else if (available.y > 1f) addShown = true
                return Offset.Zero
            }
        }
    }
    // Several archives can carry the same label (four Angry Birds games all
    // say "Angry Birds"); those rows also show their package name.
    val sharedLabels = remember(apps) {
        apps.groupBy { it.label.trim().lowercase(Locale.ROOT) }.filterValues { it.size > 1 }.keys
    }

    Scaffold(
        modifier = Modifier.nestedScroll(hideOnScroll),
        topBar = {
            TopAppBar(
                navigationIcon = {
                    if (searching) {
                        IconButton(onClick = {
                            searching = false
                            onQueryChange("")
                        }) {
                            Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = stringResource(R.string.close_search))
                        }
                    } else {
                        AppMark(Modifier.padding(start = 16.dp, end = 4.dp).size(28.dp))
                    }
                },
                title = {
                    if (searching) {
                        TextField(
                            value = query,
                            onValueChange = onQueryChange,
                            singleLine = true,
                            placeholder = { Text(stringResource(R.string.search_hint)) },
                            colors = TextFieldDefaults.colors(
                                focusedContainerColor = Color.Transparent,
                                unfocusedContainerColor = Color.Transparent,
                                focusedIndicatorColor = Color.Transparent,
                                unfocusedIndicatorColor = Color.Transparent,
                            ),
                            modifier = Modifier.fillMaxWidth().focusRequester(searchFocus),
                        )
                        LaunchedEffect(Unit) { searchFocus.requestFocus() }
                    } else {
                        // The product name only: the debug build's launcher
                        // label ("Throwback32 Debug") took two lines here on
                        // a phone with a larger font.
                        Text(stringResource(R.string.shell_title), maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                },
                actions = {
                    if (searching) {
                        if (query.isNotEmpty()) {
                            IconButton(onClick = { onQueryChange("") }) {
                                Icon(Icons.Filled.Close, contentDescription = stringResource(R.string.clear_search))
                            }
                        }
                    } else {
                        IconButton(onClick = { searching = true }) {
                            Icon(Icons.Filled.Search, contentDescription = stringResource(R.string.search_hint))
                        }
                        IconButton(onClick = onSettings) {
                            Icon(Icons.Filled.Settings, contentDescription = stringResource(R.string.settings))
                        }
                    }
                },
            )
        },
        floatingActionButton = {
            AnimatedVisibility(
                visible = addShown || busy || !listState.canScrollForward,
                enter = scaleIn() + fadeIn(),
                exit = scaleOut() + fadeOut(),
            ) {
                ExtendedFloatingActionButton(
                    onClick = { if (!busy) onAddApk() },
                    icon = {
                        if (busy) {
                            CircularProgressIndicator(Modifier.size(24.dp), strokeWidth = 2.dp)
                        } else {
                            Icon(Icons.Filled.Add, contentDescription = null)
                        }
                    },
                    text = { Text(stringResource(R.string.add_game)) },
                )
            }
        },
    ) { padding ->
        Column(Modifier.fillMaxSize().padding(padding)) {
            banner()
            if (message.isNotEmpty()) {
                Text(
                    message,
                    color = MaterialTheme.colorScheme.error,
                    style = MaterialTheme.typography.bodyMedium,
                    modifier = Modifier
                        .padding(horizontal = 16.dp, vertical = 8.dp)
                        .testTag(LAUNCH_ERROR_TAG),
                )
            }
            if (apps.isEmpty()) {
                Column(
                    Modifier.fillMaxSize().padding(32.dp),
                    verticalArrangement = Arrangement.Center,
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Text(
                        stringResource(if (query.isEmpty()) R.string.empty_title else R.string.search_empty),
                        style = MaterialTheme.typography.titleMedium,
                        textAlign = TextAlign.Center,
                    )
                    if (query.isEmpty()) {
                        Spacer(Modifier.height(8.dp))
                        Text(
                            stringResource(R.string.empty_hint),
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            textAlign = TextAlign.Center,
                        )
                    }
                }
            } else {
                // The bottom padding keeps the last row's Play button clear
                // of the floating Add button.
                LazyColumn(Modifier.fillMaxSize(), state = listState, contentPadding = PaddingValues(bottom = 96.dp)) {
                    items(apps, key = { it.path }) { app ->
                        GameRow(
                            app = app,
                            starting = running == app.path,
                            alive = alive == app.path,
                            showPackage = app.label.trim().lowercase(Locale.ROOT) in sharedLabels,
                            onLaunch = { onLaunch(app) },
                            onDetails = { onDetails(app) },
                            onClose = onClose,
                            fix = fix(app),
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun GameRow(
    app: ApkInfo,
    starting: Boolean,
    alive: Boolean,
    showPackage: Boolean,
    onLaunch: () -> Unit,
    onDetails: () -> Unit,
    onClose: () -> Unit,
    fix: FoundFix?,
) {
    ListItem(
        modifier = if (alive) {
            Modifier.combinedClickable(onLongClick = onDetails, onClick = onLaunch)
        } else {
            Modifier.clickable(onClick = onDetails)
        },
        leadingContent = { AppIcon(app, Modifier.size(48.dp).alpha(if (starting) 0.4f else 1f)) },
        headlineContent = { Text(app.label, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        supportingContent = {
            Column {
                if (alive) {
                    Text(stringResource(R.string.game_running), color = MaterialTheme.colorScheme.primary)
                }
                if (app.version.isNotBlank()) {
                    Text(app.version, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                app.note?.let { GameNoteLine(it) }
                fix?.let { Text(stringResource(R.string.fix_row), color = MaterialTheme.colorScheme.primary) }
                if (showPackage) {
                    // Whole, over two lines if it must, broken only after a
                    // dot (a zero-width space there): the part that tells the
                    // games apart is often at the end (…angrybirdsstarwars.ads.iap).
                    Text(app.packageName.replace(".", ".\u200B"), maxLines = 2, overflow = TextOverflow.Ellipsis)
                }
            }
        },
        trailingContent = {
            if (starting) {
                CircularProgressIndicator(Modifier.size(24.dp), strokeWidth = 2.dp)
            } else if (alive) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    IconButton(onClick = onClose) {
                        Icon(Icons.Filled.Close, contentDescription = stringResource(R.string.close_game))
                    }
                    Button(onClick = onLaunch) {
                        Text(stringResource(R.string.resume_game))
                    }
                }
            } else {
                FilledTonalButton(onClick = onLaunch) {
                    Icon(Icons.Filled.PlayArrow, contentDescription = null, modifier = Modifier.size(18.dp))
                    Spacer(Modifier.width(6.dp))
                    Text(stringResource(R.string.launch))
                }
            }
        },
    )
}

@Composable
internal fun SectionTitle(text: String) {
    Text(
        text,
        color = MaterialTheme.colorScheme.primary,
        style = MaterialTheme.typography.titleSmall,
        modifier = Modifier.padding(start = 16.dp, end = 16.dp, top = 20.dp, bottom = 4.dp),
    )
}

@Composable
private fun InfoLine(label: String, value: String) {
    ListItem(
        headlineContent = { Text(value) },
        overlineContent = { Text(label) },
    )
}

/**
 * "Clear saved translations": the size of the blocks the runtime saved for
 * this game's next start ([savedBytes], -1 while it is read); a tap deletes
 * them. Greyed out while the game starts or is alive, and when nothing is saved.
 */
@Composable
private fun SavedTranslationsRow(savedBytes: Long, enabled: Boolean, alive: Boolean, onClear: () -> Unit) {
    val supporting = when {
        savedBytes < 0 -> null
        savedBytes == 0L -> stringResource(R.string.saved_code_none)
        alive -> stringResource(R.string.game_close_first)
        !enabled -> stringResource(R.string.saved_code_running)
        else -> stringResource(R.string.saved_code_size, sizeLabel(savedBytes))
    }
    ListItem(
        leadingContent = { Icon(Icons.Filled.Delete, contentDescription = null) },
        headlineContent = { Text(stringResource(R.string.saved_code_clear)) },
        supportingContent = supporting?.let { { Text(it) } },
        modifier = Modifier
            .clickable(enabled = enabled, onClick = onClear)
            .alpha(if (enabled) 1f else 0.38f),
    )
}

/**
 * The frame rate [app] is started with, picked from what the panel offers now.
 * Not shown on a panel that has only the default to offer.
 */
@Composable
private fun FrameRateRow(app: ApkInfo) {
    val context = LocalContext.current
    val choices = remember(app.packageName) {
        runCatching { FrameRates.choices(context.display) }.getOrDefault(emptyList())
    }
    if (choices.size < 2) {
        return
    }
    var stored by remember(app.packageName) { mutableStateOf(GuestFrameRate.stored(context, app.packageName)) }
    var picking by remember { mutableStateOf(false) }
    val rate = FrameRates.usable(stored, choices)
    SettingsRow(
        title = stringResource(R.string.frame_rate),
        summary = stringResource(R.string.frame_rate_value, rate.toInt()),
        onClick = { picking = true },
    )
    if (picking) {
        FrameRateDialog(
            title = stringResource(R.string.frame_rate),
            rate = rate,
            choices = choices,
            onPick = {
                GuestFrameRate.store(context, app.packageName, it)
                stored = it
                picking = false
            },
            onDismiss = { picking = false },
        )
    }
}

/** One of [choices] for a game; root mode's home shows it too. */
@Composable
internal fun FrameRateDialog(
    title: String,
    rate: Float,
    choices: List<Float>,
    onPick: (Float) -> Unit,
    onDismiss: () -> Unit,
) {
    ChoiceDialog(
        title = title,
        options = choices.map {
            Choice(
                it,
                stringResource(R.string.frame_rate_value, it.toInt()),
                if (it == FrameRates.RATE) stringResource(R.string.frame_rate_default) else null,
            )
        },
        selected = rate,
        onPick = onPick,
        onDismiss = onDismiss,
        description = stringResource(R.string.frame_rate_detail),
    )
}

/** Asphalt 8's 60 fps switch ([FpsLimit]); from its next start. */
@Composable
private fun SixtyFpsRow(app: ApkInfo) {
    val context = LocalContext.current
    fun now() = GuestFpsLimit.decide(context, app.packageName, app.versionCode)
    var decided by remember(app) { mutableStateOf(now()) }
    var asking by remember { mutableStateOf(false) }
    fun pick(high: Boolean) {
        GuestFpsLimit.store(context, app.packageName, high)
        decided = now()
    }
    fun switch(high: Boolean) {
        if (high) asking = true else pick(false)
    }
    ListItem(
        modifier = Modifier.clickable(role = Role.Switch) { switch(!decided.on) },
        headlineContent = { Text(stringResource(R.string.sixty_fps)) },
        supportingContent = if (decided.on) {
            // Said here too: a tested setting comes on without the box below.
            { SettingDetail(R.string.sixty_fps_warning, decided) }
        } else {
            null
        },
        trailingContent = { Switch(checked = decided.on, onCheckedChange = { switch(it) }) },
    )
    if (asking) {
        SixtyFpsWarning(
            onTurnOn = {
                asking = false
                pick(true)
            },
            onDismiss = { asking = false },
        )
    }
}

/** What a switch of the page does, and that we turned it on, when we did ([TestedGames]). */
@Composable
private fun SettingDetail(@StringRes detail: Int, decided: TestedSettings.Decision) {
    Column {
        if (decided.tested) {
            TestedNote()
        }
        Text(stringResource(detail))
    }
}

/** Beside a setting that is on because we tested the game with it; root mode's home shows it too. */
@Composable
internal fun TestedNote() {
    Text(
        stringResource(R.string.tested_setting),
        color = MaterialTheme.colorScheme.primary,
        style = MaterialTheme.typography.labelMedium,
    )
}

/** What 60 fps costs, said before it is turned on; root mode's home shows it too. */
@Composable
internal fun SixtyFpsWarning(onTurnOn: () -> Unit, onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.sixty_fps)) },
        text = { Text(stringResource(R.string.sixty_fps_warning), Modifier.verticalScroll(rememberScrollState())) },
        confirmButton = {
            TextButton(onClick = onTurnOn) { Text(stringResource(R.string.turn_on)) }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) }
        },
    )
}

/** Whether an old game is drawn at 1080 ([GuestScreen.sharp]); from its next start. */
@Composable
private fun SharpPictureRow(app: ApkInfo) {
    val context = LocalContext.current
    fun now() = GuestScreen.sharp(context, app.packageName, app.versionCode)
    var decided by remember(app) { mutableStateOf(now()) }
    fun pick(on: Boolean) {
        GuestScreen.setSharp(context, app.packageName, on)
        decided = now()
    }
    ListItem(
        modifier = Modifier.clickable(role = Role.Switch) { pick(!decided.on) },
        headlineContent = { Text(stringResource(R.string.sharp_picture)) },
        supportingContent = { SettingDetail(R.string.sharp_picture_detail, decided) },
        trailingContent = { Switch(checked = decided.on, onCheckedChange = { pick(it) }) },
    )
}

/** Whether the game plays without a network ([GuestOffline]); from its next start. */
@Composable
private fun OfflineRow(app: ApkInfo) {
    val context = LocalContext.current
    fun now() = GuestOffline.decide(context, app.packageName, app.versionCode)
    var decided by remember(app) { mutableStateOf(now()) }
    fun pick(on: Boolean) {
        GuestOffline.store(context, app.packageName, on)
        decided = now()
    }
    ListItem(
        modifier = Modifier.clickable(role = Role.Switch) { pick(!decided.on) },
        headlineContent = { Text(stringResource(R.string.offline)) },
        supportingContent = { SettingDetail(R.string.offline_detail, decided) },
        trailingContent = { Switch(checked = decided.on, onCheckedChange = { pick(it) }) },
    )
}

@Composable
fun DetailsScreen(
    app: ApkInfo,
    launching: Boolean,
    alive: Boolean,
    onClose: () -> Unit,
    launchError: String,
    onLaunch: () -> Unit,
    onDelete: () -> Unit,
    onWorks: () -> Unit,
    onBack: () -> Unit,
    savedBytes: Long,
    onClearSaved: () -> Unit,
    /** The line of a fix of this game, above "Does this game work?". */
    fix: @Composable () -> Unit = {},
) {
    Scaffold(topBar = { SubScreenBar(app.label, onBack) }) { padding ->
        Column(Modifier.fillMaxSize().padding(padding)) {
            Column(Modifier.weight(1f).verticalScroll(rememberScrollState())) {
                ListItem(
                    leadingContent = { AppIcon(app, Modifier.size(56.dp)) },
                    headlineContent = {
                        Text(app.label, style = MaterialTheme.typography.titleLarge, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    },
                    supportingContent = {
                        Column {
                            Text("${app.packageName} · ${app.version}", maxLines = 2, overflow = TextOverflow.Ellipsis)
                            app.note?.let { GameNoteLine(it) }
                        }
                    },
                )
                fix()
                OutlinedButton(
                    onClick = onWorks,
                    modifier = Modifier.fillMaxWidth().padding(start = 16.dp, end = 16.dp, bottom = 12.dp),
                ) {
                    Icon(Icons.Filled.ThumbUp, contentDescription = null, modifier = Modifier.size(18.dp))
                    Spacer(Modifier.width(8.dp))
                    Text(stringResource(R.string.works_ask))
                }
                HorizontalDivider()
                InfoLine(stringResource(R.string.size), sizeLabel(app.sizeBytes))
                InfoLine(stringResource(R.string.version), app.version)
                InfoLine("ARMv7", arm32Label(app))
                InfoLine("ARM64", arm64Label(app))
                SavedTranslationsRow(savedBytes, enabled = !launching && !alive && savedBytes > 0, alive = alive, onClear = onClearSaved)
                FrameRateRow(app)
                if (app.packageName == FpsLimit.PACKAGE) {
                    SixtyFpsRow(app)
                }
                if (app.targetSdk != null && GuestScreen.canSharpen(app.targetSdk)) {
                    SharpPictureRow(app)
                }
                OfflineRow(app)
                SectionTitle(stringResource(R.string.libraries))
                val libraries = app.arm32 + app.arm64
                Column(Modifier.padding(horizontal = 16.dp, vertical = 4.dp)) {
                    if (libraries.isEmpty()) {
                        Text(stringResource(R.string.none), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    } else {
                        for (name in libraries) {
                            Text(name, style = MaterialTheme.typography.bodyMedium)
                        }
                    }
                }
                Spacer(Modifier.height(16.dp))
            }

            if (launching || launchError.isNotEmpty()) {
                Text(
                    if (launchError.isNotEmpty()) launchError else stringResource(R.string.launching),
                    color = if (launchError.isNotEmpty()) {
                        MaterialTheme.colorScheme.error
                    } else {
                        MaterialTheme.colorScheme.onSurfaceVariant
                    },
                    style = MaterialTheme.typography.bodyMedium,
                    modifier = Modifier.padding(horizontal = 16.dp, vertical = 6.dp)
                        .then(if (launchError.isNotEmpty()) Modifier.testTag(LAUNCH_ERROR_TAG) else Modifier),
                )
            }
            Row(Modifier.fillMaxWidth().padding(16.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                // A live game still uses its files: it is closed first.
                OutlinedButton(onClick = if (alive) onClose else onDelete, modifier = Modifier.weight(1f)) {
                    Text(stringResource(if (alive) R.string.close_game else R.string.delete))
                }
                Button(onClick = onLaunch, enabled = !launching, modifier = Modifier.weight(1f)) {
                    Icon(Icons.Filled.PlayArrow, contentDescription = null, modifier = Modifier.size(18.dp))
                    Spacer(Modifier.width(6.dp))
                    Text(stringResource(if (alive) R.string.resume_game else R.string.launch))
                }
            }
        }
    }
}

/** Languages offered by Settings, in the order the selector shows them. */
private val LANGUAGE_TAGS = listOf("", "en", "ru", "es", "zh", "hi")

@Composable
private fun languageName(tag: String): String = when (tag) {
    "" -> stringResource(R.string.language_system)
    "en" -> "English"
    "ru" -> "Русский"
    "es" -> "Español"
    "zh" -> "中文"
    "hi" -> "हिन्दी"
    else -> tag
}

@Composable
private fun themeName(mode: AppNightMode.Mode): String = when (mode) {
    AppNightMode.Mode.SYSTEM -> stringResource(R.string.language_system)
    AppNightMode.Mode.LIGHT -> stringResource(R.string.theme_light)
    AppNightMode.Mode.DARK -> stringResource(R.string.theme_dark)
}

@Composable
fun SettingsScreen(
    localeTag: String,
    /** A game is alive: a new language rebuilds the activity, which would end it. */
    alive: Boolean,
    logLevel: Int,
    widescreen: Boolean,
    version: String,
    updateStatus: Updates.Status,
    nightMode: AppNightMode.Mode,
    onLocale: (String) -> Unit,
    onNightMode: (AppNightMode.Mode) -> Unit,
    onLogLevel: (Int) -> Unit,
    onWidescreen: (Boolean) -> Unit,
    autoUpdates: Boolean,
    onAutoUpdates: (Boolean) -> Unit,
    selfUpdates: Boolean,
    onSelfUpdates: (Boolean) -> Unit,
    /** Android lets this app install updates; else the row opens Android's switch ([onAllowInstall]). */
    installAllowed: Boolean,
    onAllowInstall: () -> Unit,
    crashMode: CrashReports.Mode,
    onCrashMode: (CrashReports.Mode) -> Unit,
    onCheckUpdates: () -> Unit,
    onAbout: () -> Unit,
    onBack: () -> Unit,
) {
    var languageOpen by remember { mutableStateOf(false) }
    var themeOpen by remember { mutableStateOf(false) }
    var logLevelOpen by remember { mutableStateOf(false) }
    var crashModeOpen by remember { mutableStateOf(false) }

    Scaffold(topBar = { SubScreenBar(stringResource(R.string.settings), onBack) }) { padding ->
        Column(Modifier.fillMaxSize().padding(padding).verticalScroll(rememberScrollState())) {
            SettingsRow(
                title = stringResource(R.string.language),
                summary = languageName(localeTag),
                note = if (alive) stringResource(R.string.game_close_first) else null,
                onClick = { if (!alive) languageOpen = true },
            )
            SettingsRow(
                title = stringResource(R.string.theme),
                summary = themeName(nightMode),
                onClick = { themeOpen = true },
            )
            // The log is the only diagnostic channel there is, so how much
            // of it is kept belongs next to the language, not behind a
            // developer property that needs adb.
            SettingsRow(
                title = stringResource(R.string.log_level),
                summary = stringResource(logLevelLabel(logLevel)),
                onClick = { logLevelOpen = true },
            )
            ListItem(
                modifier = Modifier.clickable(role = Role.Switch) { onWidescreen(!widescreen) },
                headlineContent = { Text(stringResource(R.string.widescreen)) },
                supportingContent = {
                    Text(stringResource(if (widescreen) R.string.widescreen_on else R.string.widescreen_off))
                },
                trailingContent = { Switch(checked = widescreen, onCheckedChange = onWidescreen) },
            )
            SettingsRow(
                title = stringResource(R.string.crash_reports),
                summary = stringResource(crashModeLabel(crashMode)),
                note = stringResource(R.string.crash_reports_note),
                onClick = { crashModeOpen = true },
            )
            // The row is also the answer: its summary is the state of the
            // last check, so a tap that finds nothing new still says so.
            if (Updates.enabled) {
                SettingsRow(
                    title = stringResource(R.string.updates),
                    summary = updateSummary(updateStatus),
                    onClick = onCheckUpdates,
                )
            }
            // Also the root module's update notice, so it shows in every build.
            ListItem(
                modifier = Modifier.clickable(role = Role.Switch) { onAutoUpdates(!autoUpdates) },
                headlineContent = { Text(stringResource(R.string.update_auto)) },
                supportingContent = {
                    Text(stringResource(if (autoUpdates) R.string.update_auto_on else R.string.update_auto_off))
                },
                trailingContent = { Switch(checked = autoUpdates, onCheckedChange = onAutoUpdates) },
            )
            if (SelfUpdate.supported) {
                val on = autoUpdates && selfUpdates
                val missing = on && !installAllowed
                ListItem(
                    modifier = Modifier.clickable(enabled = autoUpdates, role = if (missing) Role.Button else Role.Switch) {
                        if (missing) onAllowInstall() else onSelfUpdates(!selfUpdates)
                    },
                    headlineContent = { Text(stringResource(R.string.update_self)) },
                    supportingContent = {
                        Text(
                            stringResource(
                                when {
                                    missing -> R.string.update_self_allow
                                    on -> R.string.update_self_on
                                    else -> R.string.update_auto_off
                                },
                            ),
                            color = if (missing) MaterialTheme.colorScheme.error else Color.Unspecified,
                        )
                    },
                    trailingContent = { Switch(checked = on, enabled = autoUpdates, onCheckedChange = onSelfUpdates) },
                )
            }
            SettingsRow(
                title = stringResource(R.string.about),
                summary = "${stringResource(R.string.version_label)} $version",
                onClick = onAbout,
            )
        }
    }

    if (languageOpen) {
        ChoiceDialog(
            title = stringResource(R.string.language),
            options = LANGUAGE_TAGS.map { Choice(it, languageName(it)) },
            selected = localeTag,
            onPick = {
                languageOpen = false
                onLocale(it)
            },
            onDismiss = { languageOpen = false },
        )
    }

    if (themeOpen) {
        ChoiceDialog(
            title = stringResource(R.string.theme),
            options = AppNightMode.Mode.entries.map { Choice(it, themeName(it)) },
            selected = nightMode,
            onPick = {
                themeOpen = false
                onNightMode(it)
            },
            onDismiss = { themeOpen = false },
        )
    }

    if (logLevelOpen) {
        // Quietest first: the top of the list is the setting a user picks when
        // a game is fine and the log is only kept in case it stops being fine.
        ChoiceDialog(
            title = stringResource(R.string.log_level),
            options = ArmbatLog.LEVELS.map { Choice(it, stringResource(logLevelLabel(it))) },
            selected = logLevel,
            onPick = {
                logLevelOpen = false
                onLogLevel(it)
            },
            onDismiss = { logLevelOpen = false },
        )
    }

    if (crashModeOpen) {
        ChoiceDialog(
            title = stringResource(R.string.crash_reports),
            description = stringResource(R.string.crash_reports_question),
            // "Send automatically" needs a report server; a build without
            // one (the preview) offers only Ask and Off.
            options = listOfNotNull(
                Choice(CrashReports.Mode.ASK, stringResource(R.string.crash_mode_ask), stringResource(R.string.crash_mode_ask_detail)),
                if (CrashReports.canSend) {
                    Choice(CrashReports.Mode.AUTO, stringResource(R.string.crash_mode_auto), stringResource(R.string.crash_mode_auto_detail))
                } else {
                    null
                },
                Choice(CrashReports.Mode.OFF, stringResource(R.string.crash_mode_off)),
            ),
            selected = crashMode,
            onPick = {
                crashModeOpen = false
                onCrashMode(it)
            },
            onDismiss = { crashModeOpen = false },
        )
    }
}

@StringRes
private fun crashModeLabel(mode: CrashReports.Mode): Int = when (mode) {
    CrashReports.Mode.ASK -> R.string.crash_mode_ask
    CrashReports.Mode.AUTO -> R.string.crash_mode_auto
    CrashReports.Mode.OFF -> R.string.crash_mode_off
}

/** The string a level is shown as; the log itself records the English name. */
@StringRes
private fun logLevelLabel(level: Int): Int = when (level) {
    ArmbatLog.OFF -> R.string.log_level_off
    ArmbatLog.ERROR -> R.string.log_level_error
    ArmbatLog.WARN -> R.string.log_level_warn
    ArmbatLog.DEBUG -> R.string.log_level_debug
    ArmbatLog.TRACE -> R.string.log_level_trace
    else -> R.string.log_level_info
}

/** What the update row says under its title: the channel, and the last answer. */
@Composable
private fun updateSummary(status: Updates.Status): String {
    val channel = stringResource(
        if (Updates.channel == Updates.NIGHTLY) {
            R.string.update_channel_nightly
        } else {
            R.string.update_channel_release
        },
    )
    return when (status) {
        Updates.Status.Idle -> stringResource(R.string.update_check, channel)
        Updates.Status.Checking -> stringResource(R.string.update_checking)
        Updates.Status.UpToDate -> stringResource(R.string.update_up_to_date, channel)
        is Updates.Status.Available -> stringResource(
            R.string.update_available,
            status.update.version,
        )
        is Updates.Status.Failed -> stringResource(R.string.update_failed)
    }
}

/** A settings entry: its title, and the current value underneath. */
@Composable
internal fun SettingsRow(title: String, summary: String, note: String? = null, onClick: () -> Unit) {
    ListItem(
        modifier = Modifier.clickable(onClick = onClick),
        headlineContent = { Text(title) },
        supportingContent = {
            Column {
                Text(summary)
                if (note != null) {
                    Text(
                        note,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(top = 4.dp),
                    )
                }
            }
        },
    )
}

/** One answer of a [ChoiceDialog]; [detail] is a second, smaller line. */
internal data class Choice<T>(val value: T, val label: String, val detail: String? = null)

/** A list of exclusive choices: Material's confirmation dialog with radio buttons. */
@Composable
internal fun <T> ChoiceDialog(
    title: String,
    options: List<Choice<T>>,
    selected: T,
    onPick: (T) -> Unit,
    onDismiss: () -> Unit,
    description: String? = null,
) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                if (description != null) {
                    Text(description, modifier = Modifier.padding(bottom = 8.dp))
                }
                for (option in options) {
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .selectable(
                                selected = option.value == selected,
                                role = Role.RadioButton,
                                onClick = { onPick(option.value) },
                            )
                            .padding(vertical = 8.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        RadioButton(selected = option.value == selected, onClick = null)
                        Spacer(Modifier.width(16.dp))
                        Column {
                            Text(option.label, style = MaterialTheme.typography.bodyLarge)
                            if (option.detail != null) {
                                Text(
                                    option.detail,
                                    style = MaterialTheme.typography.bodyMedium,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                )
                            }
                        }
                    }
                }
            }
        },
        confirmButton = {},
        dismissButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) }
        },
    )
}

/**
 * An alert the user has to acknowledge: the container never uses a floating
 * snack text for something that matters.
 */
@Composable
fun MessageDialog(title: String, text: String?, onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = if (text.isNullOrEmpty()) null else ({ Text(text) }),
        confirmButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.ok)) }
        },
    )
}

/**
 * The offer of a newer build, with the state of the download and two answers.
 * The download starts only after the user asks for it, because a nightly is
 * tens of megabytes over a connection the user may be paying for.
 */
@Composable
fun UpdateDialog(
    version: String,
    download: Int,
    onInstall: () -> Unit,
    onDismiss: () -> Unit,
) {
    // -1 means nothing is being fetched: the dialog is a question again.
    val busy = download >= 0
    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        title = { Text(stringResource(R.string.update_title)) },
        text = {
            Column {
                Text(
                    if (busy) {
                        stringResource(R.string.update_downloading, download)
                    } else {
                        stringResource(R.string.update_detail, version)
                    },
                )
                if (busy) {
                    Spacer(Modifier.height(16.dp))
                    LinearProgressIndicator(progress = { download / 100f }, modifier = Modifier.fillMaxWidth())
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onInstall, enabled = !busy) { Text(stringResource(R.string.update_now)) }
        },
        dismissButton = {
            TextButton(onClick = onDismiss, enabled = !busy) { Text(stringResource(R.string.update_later)) }
        },
    )
}

/** What the container is, which build this is, and whose work it stands on. */
@Composable
fun AboutScreen(appCount: Int, version: String, onBack: () -> Unit) {
    Scaffold(topBar = { SubScreenBar(stringResource(R.string.about), onBack) }) { padding ->
        Column(
            Modifier
                .fillMaxSize()
                .padding(padding)
                .verticalScroll(rememberScrollState()),
        ) {
            Column(
                Modifier.fillMaxWidth().padding(horizontal = 24.dp, vertical = 24.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                AppMark(Modifier.size(72.dp))
                Spacer(Modifier.height(16.dp))
                Text(stringResource(R.string.app_name), style = MaterialTheme.typography.headlineSmall)
                Spacer(Modifier.height(4.dp))
                Text(
                    "${stringResource(R.string.version_label)} $version",
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Text(
                    pluralStringResource(R.plurals.app_count, appCount, appCount),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(16.dp))
                Text(
                    stringResource(R.string.about_description),
                    style = MaterialTheme.typography.bodyLarge,
                    textAlign = TextAlign.Center,
                )
            }
            HorizontalDivider()
            SectionTitle(stringResource(R.string.about_credits))
            // The same credits as the README, in the same order.
            CreditRow("armbat", stringResource(R.string.about_credit_armbat))
            CreditRow("Dynarmic", stringResource(R.string.about_credit_dynarmic))
            CreditRow("THUMB", stringResource(R.string.about_credit_thumb))
            CreditRow("ZettaBridge", stringResource(R.string.about_credit_thanks))
            SectionTitle(stringResource(R.string.about_licence))
            Text(
                stringResource(R.string.about_licence_text),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 8.dp),
            )
            Spacer(Modifier.height(24.dp))
        }
    }
}

@Composable
private fun CreditRow(name: String, text: String) {
    ListItem(headlineContent = { Text(name) }, supportingContent = { Text(text) })
}

@Composable
private fun arm32Label(app: ApkInfo): String = when {
    app.arm32.isNotEmpty() -> app.arm32.size.toString()
    app.arm64.isNotEmpty() -> stringResource(R.string.arm32_none_arm64)
    else -> stringResource(R.string.arm32_none_java)
}

@Composable
private fun arm64Label(app: ApkInfo): String = when {
    app.arm64.isNotEmpty() -> app.arm64.size.toString()
    else -> stringResource(R.string.none)
}

@Composable
private fun sizeLabel(bytes: Long): String {
    val megabytes = bytes / 1048576.0
    return if (megabytes >= 1.0) {
        String.format(Locale.US, "%.1f %s", megabytes, stringResource(R.string.unit_mb))
    } else {
        String.format(Locale.US, "%.0f %s", bytes / 1024.0, stringResource(R.string.unit_kb))
    }
}
