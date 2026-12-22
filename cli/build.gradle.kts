plugins {
    id("org.jetbrains.kotlin.jvm")
    jacoco
    application
}

application {
    mainClass.set("com.hamanpaul.liukai.cli.MainKt")
    applicationName = "liu-kai-cli"
}

dependencies {
    implementation(project(":core"))
}
