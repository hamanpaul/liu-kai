package com.hamanpaul.liukai.testhost

import android.annotation.SuppressLint
import android.content.AttributionSource
import android.content.Context
import android.content.ContextWrapper
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.media.ImageReader
import android.os.IBinder
import android.os.Looper

/**
 * 重現 Android Auto 的私有虛擬螢幕：系統把輸入法綁到它無權存取的螢幕，拒絕掛載鍵盤視窗，再要求隱藏鍵盤。
 * 建立這種螢幕需要 shell 權限，以 adb shell 執行（主螢幕需已顯示鍵盤）：
 * `CLASSPATH=<本 APK 路徑> app_process / com.hamanpaul.liukai.testhost.PrivateDisplay`
 */
@SuppressLint("PrivateApi", "DiscouragedPrivateApi", "BlockedPrivateApi")
object PrivateDisplay {
    private const val IME = "com.hamanpaul.liukai"
    private const val SHELL = "com.android.shell"
    // OWN_CONTENT_ONLY、SUPPORTS_TOUCH、DESTROY_CONTENT_ON_REMOVAL、TRUSTED、OWN_DISPLAY_GROUP、
    // ALWAYS_UNLOCKED、TOUCH_FEEDBACK_DISABLED、OWN_FOCUS；不含 PUBLIC
    private val FLAGS = listOf(3, 6, 8, 10, 11, 12, 13, 14).sumOf { 1 shl it }
    private const val POLICY_LOCAL = 0
    private const val POLICY_HIDE = 2

    private class ShellContext(base: Context) : ContextWrapper(base) {
        override fun getPackageName() = SHELL
        override fun getOpPackageName() = SHELL
        override fun getAttributionSource() = AttributionSource.Builder(android.os.Process.SHELL_UID).setPackageName(SHELL).build()
        override fun getApplicationContext() = this
    }

    private fun sh(command: String) =
        ProcessBuilder("sh", "-c", command).redirectErrorStream(true).start().inputStream.bufferedReader().readText().trim()

    @JvmStatic
    fun main(args: Array<String>) {
        Looper.prepareMainLooper()
        val activityThread = Class.forName("android.app.ActivityThread")
        val system = activityThread.getMethod("getSystemContext").invoke(activityThread.getMethod("systemMain").invoke(null))
        val displays = DisplayManager::class.java.getDeclaredConstructor(Context::class.java)
            .apply { isAccessible = true }.newInstance(ShellContext(system as Context))
        val binder = Class.forName("android.os.ServiceManager").getMethod("getService", String::class.java).invoke(null, "window")
        val windows = Class.forName("android.view.IWindowManager\$Stub").getMethod("asInterface", IBinder::class.java).invoke(null, binder)
        val imePolicy = windows.javaClass.getMethod("setDisplayImePolicy", Int::class.java, Int::class.java)

        val before = sh("pidof $IME")
        sh("logcat -c")
        val reader = ImageReader.newInstance(1, 1, PixelFormat.RGBA_8888, 2)
        val display = displays.createVirtualDisplay("liukai-private", 1, 1, 160, reader.surface, FLAGS)
        val id = display.display.displayId
        fun focusEditor() {
            sh("am start --display $id -f 0x18000000 --ez keep_ime true -n com.hamanpaul.liukai.testhost/.HostActivity")
            Thread.sleep(2_000)
        }
        imePolicy.invoke(windows, id, POLICY_LOCAL)
        focusEditor()
        imePolicy.invoke(windows, id, POLICY_HIDE)
        focusEditor()
        display.release()
        Thread.sleep(1_000)

        val log = sh("logcat -d")
        println("rejected=${"does not have access: $id." in log}")
        println("hide_requested=${"HIDE_DISPLAY_IME_POLICY_HIDE" in log}")
        println("ime_survived=${before.isNotEmpty() && sh("pidof $IME") == before}")
        System.exit(0)
    }
}
