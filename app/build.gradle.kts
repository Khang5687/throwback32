// Modified for Throwback32: unit tests run on Robolectric (org.robolectric:robolectric, Android resources included) for the no-Play tests; -Ptb32.buildTag=<tag> gives a debug build its own applicationId (dev.armbat.debug.<tag>) so builds install side by side; BuildConfig.DEX_REWRITER names the dex rewriter for its cache; the Material icons (core set) for the Material 3 shell; BuildConfig.GIT_COMMIT, REPORT_ENDPOINT and REPORT_KEY for crash reports.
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
        versionCode = 4
        versionName = "0.1.3"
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
        // Where Send report posts to, and the public key it sends along
        // (-Ptb32.reportEndpoint=..., -Ptb32.reportKey=...). Empty means this
        // build cannot send; the review screen says so and offers GitHub and
        // Share instead.
        val reportEndpoint = (findProperty("tb32.reportEndpoint") as String?)?.trim().orEmpty()
        val reportKey = (findProperty("tb32.reportKey") as String?)?.trim().orEmpty()
        buildConfigField("String", "REPORT_ENDPOINT", "\"$reportEndpoint\"")
        buildConfigField("String", "REPORT_KEY", "\"$reportKey\"")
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
        // The upload key comes from the environment and is never in the tree.
        // Without it the release build is left unsigned instead of failing.
        val keystore = System.getenv("ANDROID_KEYSTORE")
        if (keystore != null) {
            create("release") {
                storeFile = file(keystore)
                storePassword = System.getenv("KEYSTORE_PASSWORD")
                keyAlias = System.getenv("KEYSTORE_ALIAS")
                keyPassword = System.getenv("KEY_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release")
            buildConfigField("String", "BUILD_TAG", "\"\"")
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
