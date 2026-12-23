plugins {
    id("org.jetbrains.kotlin.jvm")
    jacoco
    `java-library`
}

sourceSets.test {
    resources.srcDir(rootProject.file("shared/testdata"))
}
