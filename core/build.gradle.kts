plugins {
    id("org.jetbrains.kotlin.jvm")
    jacoco
    `java-library`
}

sourceSets.test {
    resources.srcDir(rootProject.file("shared/testdata"))
}

// Separate from the production artifact and the regular JVM-only tests.
val decoderProbe by sourceSets.creating {
    java.srcDir(rootProject.file("shared/decoder/jni"))
    kotlin.srcDirs(rootProject.file("shared/decoder/jni"), rootProject.file("testpilot/workloads/decoder/kotlin"))
    compileClasspath += sourceSets.main.get().output
}

tasks.register<Jar>("decoderProbeJar") {
    archiveFileName.set("decoder-probe.jar")
    from(decoderProbe.output, sourceSets.main.get().output.classesDirs)
    from(provider {
        configurations.getByName(decoderProbe.runtimeClasspathConfigurationName)
            .filter { it.name.startsWith("kotlin-stdlib-") }.map { zipTree(it) }
    })
    exclude("META-INF/**", "module-info.class")
}
