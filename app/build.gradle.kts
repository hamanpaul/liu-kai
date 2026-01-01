import javax.inject.Inject
import org.jetbrains.kotlin.gradle.dsl.KotlinAndroidProjectExtension

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    jacoco
}

val doctorSourceProperty = providers.gradleProperty("liukai.doctorSourceCommit")
val distributionBuild = providers.gradleProperty("liukai.signForDistribution")
val a2Base = providers.environmentVariable("LIUKAI_A2_BASE")
if (distributionBuild.isPresent && !a2Base.isPresent) {
    throw GradleException("A distribution build requires LIUKAI_A2_BASE")
}
val performanceInstrumentation = providers.gradleProperty("liukai.performanceInstrumentation").orNull
if (performanceInstrumentation != null && performanceInstrumentation != "release") {
    throw GradleException("liukai.performanceInstrumentation must be release when specified")
}
val releasePerformanceTests = performanceInstrumentation == "release"
val doctorGitHead = providers.exec {
    workingDir(rootDir)
    commandLine("git", "rev-parse", "HEAD")
}.standardOutput.asText.map(String::trim)
val doctorSourceCommit = when {
    doctorSourceProperty.isPresent -> doctorSourceProperty.get()
    distributionBuild.isPresent -> doctorGitHead.get()
    else -> "0000000"
}
val doctorSourceCommitOrigin = when {
    doctorSourceProperty.isPresent -> "gradle-property"
    distributionBuild.isPresent -> "distribution-git-head"
    else -> "development-synthetic"
}
if (!doctorSourceCommit.matches(Regex("[0-9a-f]{7,40}"))) {
    throw GradleException(
        "liukai.doctorSourceCommit must be 7..40 lowercase hexadecimal characters",
    )
}

android {
    namespace = "com.hamanpaul.liukai"
    compileSdk = 35
    sourceSets["main"].java.srcDir("../shared/decoder/jni")
    if (a2Base.isPresent) {
        ndkVersion = "27.0.12077973"
        externalNativeBuild.cmake {
            path = rootProject.file("shared/decoder/jni/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    defaultConfig {
        applicationId = "com.hamanpaul.liukai"
        minSdk = 30
        targetSdk = 35
        versionCode = file("VERSION_CODE").readText().trim().toInt()
        versionName = file("VERSION").readText().trim()
        testInstrumentationRunner = if (releasePerformanceTests) {
            "com.hamanpaul.liukai.performance.PerformanceReleaseInstrumentation"
        } else {
            "com.hamanpaul.liukai.ime.TouchDiagnosticsFrameworkTest"
        }
        buildConfigField("String", "DOCTOR_SOURCE_COMMIT", "\"$doctorSourceCommit\"")
        buildConfigField("String", "DOCTOR_SOURCE_COMMIT_ORIGIN", "\"$doctorSourceCommitOrigin\"")
        buildConfigField("boolean", "BUNDLED_A2", a2Base.isPresent.toString())
        if (a2Base.isPresent) {
            externalNativeBuild.cmake.arguments += "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON"
        }
    }

    buildTypes {
        debug {
            // debug APK 以 JaCoCo offline instrumentation 建置，供 TestPilot 端對端案例量測 app 覆蓋率
            enableAndroidTestCoverage = true
        }
        release {
            // 移除未使用的程式與 Kotlin 標準函式庫；效能量測版由另一個 APK 直接呼叫 app 類別，須保留原名
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"))
            if (releasePerformanceTests) proguardFiles("performance-rules.pro")
            // Public APKs use this historical signing identity for in-place upgrades.
            // The release entry point verifies the public certificate before distribution.
            if (distributionBuild.isPresent) {
                signingConfig = signingConfigs.getByName("debug")
            }
        }
    }

    testCoverage {
        jacocoVersion = "0.8.15"
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    buildFeatures {
        buildConfig = true
    }

    // debug 版內建合成字表（與 core 單元測試共用同一份 fixture），供模擬器 E2E 使用。
    sourceSets["debug"].assets.srcDir("../core/src/test/resources/fixtures")
    if (releasePerformanceTests) {
        testBuildType = "release"
        sourceSets.getByName("androidTest").apply {
            // Isolate debug-only probes and their shared JVM tests from the release target.
            java.setSrcDirs(emptyList<String>())
            kotlin.setSrcDirs(listOf("src/performanceAndroidTest/kotlin"))
            assets.setSrcDirs(listOf("../core/src/test/resources/fixtures"))
            manifest.srcFile("src/performanceAndroidTest/AndroidManifest.xml")
        }
    } else {
        // Run the same pure Doctor regression tests on ART for device coverage.
        sourceSets["test"].java.srcDir("src/test/kotlin")
        sourceSets["androidTest"].java.srcDir("src/test/kotlin")
    }
}

if (releasePerformanceTests) {
    // KGP 2.0 also owns Kotlin roots; AGP's AndroidSourceSet.kotlin alone leaves its defaults.
    extensions.configure<KotlinAndroidProjectExtension> {
        sourceSets.configureEach {
            if (name == "androidTest") {
                kotlin.setSrcDirs(listOf("src/performanceAndroidTest/kotlin"))
            }
        }
    }
}

// 內建字表：本機有使用者自建字表時（預設 ~/prj_pri/liu-kai-data，可用 -Pliukai.tableDir 或環境變數
// LIU_KAI_DATA 指定），建置前以 liu-kai-cli bundle 編譯成 assets/bundled.liutable 內建進 APK。
// 字表原始檔不進 git；沒有字表時（例如 CI）略過，APK 不內建字表，需在設定頁匯入。
abstract class BundleTableTask @Inject constructor(private val execOps: ExecOperations) : DefaultTask() {
    @get:Optional @get:InputFile
    abstract val base: RegularFileProperty

    @get:Optional @get:InputFile
    abstract val overflow: RegularFileProperty

    @get:Optional @get:Input
    abstract val sourceCommit: Property<String>

    @get:InputFiles
    abstract val noticeSources: ConfigurableFileCollection

    @get:InputFile
    abstract val ruleReport: RegularFileProperty

    @get:InputFile
    abstract val compiler: RegularFileProperty

    @get:InputFiles
    abstract val sources: ConfigurableFileCollection

    @get:Classpath
    abstract val cliClasspath: ConfigurableFileCollection

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @TaskAction
    fun bundle() {
        val dir = outputDir.get().asFile
        dir.deleteRecursively()
        dir.mkdirs()
        // 規則差異報告原樣帶進 APK，不論有沒有第一層 A2 索引。
        ruleReport.get().asFile.copyTo(File(dir, "rule-report.tsv"), overwrite = true)
        if (base.isPresent) {
            execOps.exec {
                executable = if (File.separatorChar == '\\') "python" else "python3"
                args("-I", "-S", "-B", "-X", "utf8", compiler.get().asFile, "product", base.get().asFile,
                    File(dir, "dictionary.a2"), "--overflow", overflow.get().asFile, "--report", File(dir, "dictionary-report.txt"))
            }
            execOps.exec {
                executable = if (File.separatorChar == '\\') "python" else "python3"
                args("-I", "-S", "-B", "-X", "utf8", compiler.get().asFile.resolveSibling("engine/build_notices.py"),
                    "--commit", sourceCommit.get(), "--output", File(dir, "THIRD_PARTY_NOTICES.md"))
            }
            return
        }
        val files = sources.files.toList()
        if (!files.all { it.exists() }) {
            logger.lifecycle("找不到字表 ${files.joinToString()}：APK 不內建字表")
            return
        }
        execOps.javaexec {
            classpath = cliClasspath
            mainClass.set("com.hamanpaul.liukai.cli.MainKt")
            args(listOf("bundle") + files.map { it.path } + listOf("--out", File(dir, "bundled.liutable").path))
        }
    }
}

val cliRuntime: Configuration by configurations.creating

dependencies {
    implementation(project(":core"))
    cliRuntime(project(":cli"))
    testImplementation(kotlin("test-junit"))
    testImplementation("junit:junit:4.13.2")
    androidTestImplementation(kotlin("test-junit"))
    androidTestImplementation("junit:junit:4.13.2")
}

val tableDir = providers.gradleProperty("liukai.tableDir")
    .orElse(providers.environmentVariable("LIU_KAI_DATA"))
    .orElse(System.getProperty("user.home") + "/prj_pri/liu-kai-data")

val bundleTable by tasks.registering(BundleTableTask::class) {
    compiler.set(rootProject.layout.projectDirectory.file("shared/decoder/compile_index.py"))
    ruleReport.set(rootProject.layout.projectDirectory.file("shared/decoder/rule-report.tsv"))
    if (a2Base.isPresent) {
        sourceCommit.set(doctorGitHead)
        noticeSources.from(rootProject.files("shared/decoder/engine/build_notices.py",
            "shared/decoder/engine/public-inputs.json", "shared/decoder/engine/licenses",
            "windows/assets/THIRD_PARTY_NOTICES.md"))
        base.set(rootProject.file(a2Base.get()))
        overflow.set(rootProject.file(a2Base.get()).resolveSibling("overflow.a2"))
    } else {
        sources.from(tableDir.map { dir -> listOf("liu_ibus_final.txt", "lime_liu7.txt").map { File(dir, it) } })
    }
    cliClasspath.from(cliRuntime)
    outputDir.set(layout.buildDirectory.dir("generated/liukai-table"))
}

androidComponents {
    onVariants { variant ->
        if (variant.buildType == "release" && a2Base.isPresent) {
            // Compress DEX only. Keep JNI libraries directly loadable and 16 KiB aligned.
            variant.packaging.dex.useLegacyPackaging.set(true)
        }
        variant.sources.assets?.addGeneratedSourceDirectory(bundleTable, BundleTableTask::outputDir)
    }
}

// app 覆蓋率：TestPilot 案例在模擬器上執行後匯出的 .ec（放在 build/outputs/e2e-coverage/）。
// 門檻與報告格式和其他模組相同，設定在根目錄的 build.gradle.kts。
tasks.withType<JacocoReportBase>().configureEach {
    executionData.setFrom(fileTree(layout.buildDirectory.dir("outputs/e2e-coverage")) { include("*.ec") })
    classDirectories.setFrom(fileTree(layout.buildDirectory.dir("tmp/kotlin-classes/debug")) {
        exclude("**/R.class", "**/R$*.class", "**/BuildConfig.class")
    })
    sourceDirectories.setFrom(files("src/main/kotlin", "src/debug/kotlin"))
}
tasks.register<JacocoReport>("jacocoE2eReport")
tasks.register<JacocoCoverageVerification>("jacocoE2eCoverageVerification")
