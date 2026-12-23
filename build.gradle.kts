import org.jetbrains.kotlin.gradle.dsl.JvmTarget
import org.jetbrains.kotlin.gradle.dsl.KotlinJvmProjectExtension

plugins {
    id("com.android.application") version "8.9.1" apply false
    id("org.jetbrains.kotlin.android") version "2.0.20" apply false
    id("org.jetbrains.kotlin.jvm") version "2.0.20" apply false
}

subprojects {
    // 覆蓋率門檻：行與分支皆 100%（見 docs/superpowers/plans/2026-09-26-testpilot-full-coverage.md）
    plugins.withId("jacoco") {
        extensions.configure<JacocoPluginExtension> {
            toolVersion = "0.8.15"
        }
        tasks.withType<JacocoReport>().configureEach {
            reports {
                xml.required.set(true)
                html.required.set(true)
            }
        }
        tasks.withType<JacocoCoverageVerification>().configureEach {
            violationRules.rule {
                for (kind in listOf("LINE", "BRANCH")) {
                    limit {
                        counter = kind
                        minimum = "1.0".toBigDecimal()
                    }
                }
            }
        }
    }

    plugins.withId("org.jetbrains.kotlin.jvm") {
        extensions.configure<JavaPluginExtension> {
            sourceCompatibility = JavaVersion.VERSION_17
            targetCompatibility = JavaVersion.VERSION_17
        }
        extensions.configure<KotlinJvmProjectExtension> {
            compilerOptions.jvmTarget.set(JvmTarget.JVM_17)
        }
        dependencies {
            "testImplementation"(kotlin("test-junit"))
            "testImplementation"("junit:junit:4.13.2")
        }
        tasks.withType<JacocoReportBase>().configureEach {
            dependsOn("test")
        }
        tasks.named("check") {
            dependsOn("jacocoTestCoverageVerification")
        }
    }
}
