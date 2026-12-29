// Modified for Throwback32: unit tests run on Robolectric (org.robolectric:robolectric, Android resources included) for the no-Play tests; -Ptb32.buildTag=<tag> gives a debug build its own applicationId (dev.armbat.debug.<tag>) so builds install side by side; BuildConfig.DEX_REWRITER names the dex rewriter for its cache; the Material icons (core set) for the Material 3 shell; BuildConfig.GIT_COMMIT, REPORT_ENDPOINT and REPORT_KEY for crash reports.
// Also: the release build takes its signing key (TB32_KEYSTORE, TB32_KEYSTORE_PASSWORD, TB32_KEY_ALIAS, TB32_KEY_PASSWORD) from outside the tree and fails before building when one is missing; its applicationId is dev.throwback32 unless -Ptb32.releaseApplicationId names another, and BuildConfig.RELEASE_APPLICATION_ID carries it into every build. Crash reports go to the project's Supabase table by default; the publishable key comes from -Ptb32.reportKey or TB32_REPORT_KEY.
import java.security.MessageDigest

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

// -Ptb32.buildTag=<tag> makes a debug build that installs beside every other
// one: applicationId dev.armbat.debug.<tag>, and with it every authority,
// process name and data folder, which all derive from the applicationId (the
// guest tree on the shared storage follows BuildConfig.BUILD_TAG). Two builds
// under test then never replace each other or the build a sweep runs on.
// Without a tag the debug build stays dev.armbat.debug.
val buildTag = (findProperty("tb32.buildTag") as String?)?.trim().orEmpty()
if (buildTag.isNotEmpty() && !Regex("[a-z][a-z0-9_]{0,31}").matches(buildTag)) {
    throw GradleException("tb32.buildTag must be a lower-case package name segment, got \"$buildTag\"")
}

// A release build's signing key never lives in the tree: TB32_KEYSTORE,
// TB32_KEYSTORE_PASSWORD, TB32_KEY_ALIAS and TB32_KEY_PASSWORD, each read from
// the environment or, failing that, from a Gradle property of the same name
// (~/.gradle/gradle.properties or -P). A release task stops before it builds
// anything when one is missing (checkReleaseInputs); a debug build reads none
// of them.
fun outsideTree(name: String): String? =
    (System.getenv(name) ?: findProperty(name) as String?)?.trim()?.takeIf { it.isNotEmpty() }

val releaseSigning: Map<String, String?> =
    listOf("TB32_KEYSTORE", "TB32_KEYSTORE_PASSWORD", "TB32_KEY_ALIAS", "TB32_KEY_PASSWORD")
        .associateWith(::outsideTree)

// The release package: dev.throwback32, or -Ptb32.releaseApplicationId=<package>.
// The debug build stays dev.armbat.debug (see buildTag).
val releaseApplicationId = (findProperty("tb32.releaseApplicationId") as String?)?.trim()
    ?.takeIf { it.isNotEmpty() } ?: "dev.throwback32"
if (!Regex("[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+").matches(releaseApplicationId)) {
    throw GradleException("tb32.releaseApplicationId must be a package name, got \"$releaseApplicationId\"")
}

// The dex rewrite cache (GuestDex, GuestDexStore) is keyed by the rewriter, not
// by the container build, so a build that leaves the rewriter alone reuses the
// rewrites an earlier build or another tag made. The rewriter is these sources
// and the dex library they drive; any edit to them, comments included, makes
// every archive rewrite once more, which is the safe direction.
val dexlib2 = "com.android.tools.smali:smali-dexlib2:3.0.3"
val dexRewriter: String = MessageDigest.getInstance("SHA-256").run {
    update(dexlib2.toByteArray())
    for (name in listOf("GuestDex.kt", "GuestDexScan.kt")) {
        update(file("src/main/java/dev/armbat/$name").readBytes())
    }
    digest().joinToString("") { "%02x".format(it) }.take(16)
}

android {
    namespace = "dev.armbat"
    compileSdk = 36
    buildToolsVersion = "36.0.0"
    ndkVersion = "29.0.13113456"

    defaultConfig {
        applicationId = "dev.armbat"
        minSdk = 31
        targetSdk = 36
        versionCode = 10
        versionName = "0.1.9"
        ndk {
            abiFilters += "arm64-v8a"
        }
        // The channel is fixed where the APK is built: a tag is a release, a
        // branch build is a nightly, and the same source produces both. Nothing
        // inside an installed APK says which of the two it is, so without this
        // the updater could not stay on the channel it came from.
        val channel = (project.findProperty("armbatChannel") as String?) ?: "release"
        val buildId = (project.findProperty("armbatBuildId") as String?) ?: ""
        buildConfigField("String", "CHANNEL", "\"$channel\"")
        buildConfigField("String", "BUILD_ID", "\"$buildId\"")
        buildConfigField("String", "DEX_REWRITER", "\"$dexRewriter\"")
        // A crash report names the exact source it came from; "+dirty" marks
        // a build with changes not yet committed. A tree without git (a
        // source archive) says "unknown" rather than failing the build.
        val gitCommit = runCatching {
            val head = providers.exec { commandLine("git", "rev-parse", "--short=12", "HEAD") }
                .standardOutput.asText.get().trim()
            val dirty = providers.exec {
                commandLine("git", "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=all")
            }.standardOutput.asText.get().isNotBlank()
            if (dirty) "$head+dirty" else head
        }.getOrDefault("unknown")
        buildConfigField("String", "GIT_COMMIT", "\"$gitCommit\"")
        // Where Send report posts to, and the public key it sends along.
        // The endpoint is the crash_reports table of the project's Supabase
        // (supabase/migrations), or -Ptb32.reportEndpoint=...; the key is the
        // project's publishable key, from -Ptb32.reportKey=... or
        // TB32_REPORT_KEY, never from the tree. Without a key this build
        // cannot send; the review screen says so and offers GitHub and Share
        // instead.
        val reportEndpoint = (findProperty("tb32.reportEndpoint") as String?)?.trim()?.takeIf { it.isNotEmpty() }
            ?: "https://koghnppfpgodsvimzimm.supabase.co/rest/v1/crash_reports"
        val reportKey = ((findProperty("tb32.reportKey") as String?) ?: System.getenv("TB32_REPORT_KEY"))
            ?.trim().orEmpty()
        if (!Regex("[A-Za-z0-9._-]*").matches(reportKey)) {
            throw GradleException("tb32.reportKey / TB32_REPORT_KEY must be a plain API key")
        }
        buildConfigField("String", "REPORT_ENDPOINT", "\"$reportEndpoint\"")
        buildConfigField("String", "REPORT_KEY", "\"$reportKey\"")
        // Every build knows the release package: the dex store takes rewrites
        // from the release install and its debug builds alike, and only the
        // release install updates itself.
        buildConfigField("String", "RELEASE_APPLICATION_ID", "\"$releaseApplicationId\"")
        externalNativeBuild {
            cmake {
                targets += listOf("armbat_jni", "guestsdk")
                arguments += listOf(
                    "-DANDROID_STL=c++_static",
                    "-DANDROID_ARM_NEON=ON",
                    "-DARMBAT_GUEST_RUNTIME_BIONIC=ON",
                    // The runtime reports the APK version in its log; Gradle owns
                    // the number so there is no second copy to drift.
                    "-DARMBAT_VERSION_NAME=$versionName",
                    "-DARMBAT_VERSION_CODE=$versionCode",
                )
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../CMakeLists.txt")
            version = "3.31.6"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    buildFeatures {
        compose = true
        // The update channel and the commit a nightly was built from reach the
        // application through BuildConfig.
        buildConfig = true
    }

    // The container's android.app.NativeActivity is compiled and dexed on its own
    // (see dexGuestPlatform below): the class has to be defined by the guest
    // class loader and has to keep the platform name, so it cannot live in the
    // application's own dex.
    sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("platform").get().asFile)

    signingConfigs {
        // Only when the whole key is given; checkReleaseInputs names what is
        // missing otherwise.
        if (releaseSigning.values.all { it != null }) {
            create("release") {
                storeFile = file(releaseSigning.getValue("TB32_KEYSTORE")!!)
                storePassword = releaseSigning.getValue("TB32_KEYSTORE_PASSWORD")
                keyAlias = releaseSigning.getValue("TB32_KEY_ALIAS")
                keyPassword = releaseSigning.getValue("TB32_KEY_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release")
            buildConfigField("String", "BUILD_TAG", "\"\"")
            buildConfigField("String", "UPDATES_PAGE", "\"\"")
        }
        // A debug build installs beside the release one instead of replacing it:
        // its own package means its own data directory and its own library, so a
        // guest imported for testing never touches the real library. A tagged
        // one (see buildTag) installs beside the untagged debug build as well.
        debug {
            applicationIdSuffix = if (buildTag.isEmpty()) ".debug" else ".debug.$buildTag"
            if (buildTag.isNotEmpty()) {
                versionNameSuffix = "-$buildTag"
            }
            buildConfigField("String", "BUILD_TAG", "\"$buildTag\"")
            // -Ptb32.updatesPage=http://<host>:<port>: a debug build asks a
            // test page for updates instead of GitHub (DEVELOPING.md, "App
            // updates"). A release build has no such switch.
            val updatesPage = (findProperty("tb32.updatesPage") as String?).orEmpty()
            buildConfigField("String", "UPDATES_PAGE", "\"$updatesPage\"")
        }
    }

    packaging {
        jniLibs {
            useLegacyPackaging = false
        }
    }

    // The no-Play tests run the container's wrappers against Robolectric's
    // framework, which needs the merged manifest and resources.
    testOptions {
        unitTests.isIncludeAndroidResources = true
    }
}

// The guest's window manager inherits from the platform's WindowManagerImpl so
// that the framework can still cast it in Window.setWindowManager. That class is
// public at runtime but hidden from android.jar, so its declaration is compiled
// here for the compiler only and never packaged into the APK.
val compileHiddenPlatformStubs = tasks.register<JavaCompile>("compileHiddenPlatformStubs") {
    source = fileTree("stubs") { include("**/*.java") }
    classpath = files(androidComponents.sdkComponents.bootClasspath)
    destinationDirectory.set(layout.buildDirectory.dir("hidden-platform-stubs/classes"))
    options.compilerArgs.add("-nowarn")
}

val hiddenPlatformStubs = tasks.register<Jar>("hiddenPlatformStubs") {
    from(compileHiddenPlatformStubs.map { it.destinationDirectory })
    archiveFileName.set("hidden-platform-stubs.jar")
    destinationDirectory.set(layout.buildDirectory.dir("hidden-platform-stubs"))
}

dependencies {
    compileOnly(files(hiddenPlatformStubs))
    val composeBom = platform("androidx.compose:compose-bom:2025.09.00")
    implementation(composeBom)
    implementation("androidx.activity:activity-compose:1.10.0")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.material3:material3")
    // Material 3 no longer brings the icon set along; the core set holds every
    // glyph the shell draws (back, search, add, settings, share, play).
    implementation("androidx.compose.material:material-icons-core")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.core:core-ktx:1.13.1")
    // Rebuilds an archive's dex with its hardcoded storage paths replaced;
    // see GuestDex for why a byte patch is not enough.
    implementation(dexlib2)
    implementation("com.google.guava:guava:32.0.1-android")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.robolectric:robolectric:4.17")
    // The tests call the resolver's hidden IContentProvider methods; at run
    // time Robolectric's framework has the real class.
    testCompileOnly(files(hiddenPlatformStubs))
}

// platform/src is compiled against android.jar and dexed separately: the guest
// class loader must define android.app.NativeActivity itself, and the class has
// to carry the platform name, so it cannot ship in the application's own dex.
val platformClasses = layout.buildDirectory.dir("platform-classes")

val compileGuestPlatform = tasks.register<JavaCompile>("compileGuestPlatform") {
    source = rootProject.fileTree("platform/src") { include("**/*.java") }
    classpath = files(androidComponents.sdkComponents.bootClasspath)
    destinationDirectory.set(platformClasses)
    options.release.set(17)
}

val dexGuestPlatform = tasks.register<JavaExec>("dexGuestPlatform") {
    dependsOn(compileGuestPlatform)

    val outputDir = layout.buildDirectory.dir("platform")
    val d8Jar = androidComponents.sdkComponents.sdkDirectory.map { sdk ->
        sdk.file("build-tools/${android.buildToolsVersion}/lib/d8.jar")
    }

    classpath = files(d8Jar)
    mainClass.set("com.android.tools.r8.D8")
    inputs.dir(platformClasses)
    outputs.file(outputDir.map { it.file("guestplatform.dex") })

    doFirst {
        val out = outputDir.get().asFile
        out.deleteRecursively()
        out.mkdirs()
        val androidJar = androidComponents.sdkComponents.bootClasspath.get()
            .map { it.asFile }
            .first { it.name == "android.jar" }
        args = listOf(
            "--release", "--min-api", "31",
            "--lib", androidJar.absolutePath,
            "--output", out.absolutePath,
        ) + fileTree(platformClasses.get()).files.map { it.absolutePath }
    }

    doLast {
        val dex = outputDir.get().file("classes.dex").asFile
        check(dex.renameTo(outputDir.get().file("guestplatform.dex").asFile)) {
            "d8 did not produce classes.dex"
        }
    }
}

tasks.named("preBuild").configure {
    dependsOn(dexGuestPlatform)
}

// The release variant's package. Debug keeps defaultConfig's dev.armbat plus
// its suffix.
androidComponents {
    onVariants(selector().withBuildType("release")) { variant ->
        variant.applicationId.set(releaseApplicationId)
    }
}

val checkReleaseInputs = tasks.register("checkReleaseInputs") {
    val missing = releaseSigning.filterValues { it == null }.keys
        .map { "$it (environment variable or Gradle property)" }
    val keystore = releaseSigning["TB32_KEYSTORE"]?.let { file(it) }
    doLast {
        if (missing.isNotEmpty()) {
            throw GradleException("A release build needs these, and none of them may live in the repository:\n  " +
                missing.joinToString("\n  "))
        }
        if (keystore != null && !keystore.isFile) {
            throw GradleException("TB32_KEYSTORE points at ${keystore.path}, which is not a file")
        }
    }
}

tasks.matching { it.name == "preReleaseBuild" }.configureEach {
    dependsOn(checkReleaseInputs)
}
