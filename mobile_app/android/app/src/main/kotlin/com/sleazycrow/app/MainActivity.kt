package com.sleazycrow.app

import android.content.Intent
import android.net.Uri
import android.os.Build
import android.provider.Settings
import androidx.core.content.FileProvider
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.MethodChannel
import java.io.File

/**
 * Hosts the Flutter UI plus one small platform channel used by the in-app
 * updater ("sleazycrow/installer"):
 *  - canInstall:        may this app ask the system to install APKs?
 *  - openInstallSettings: open the "Install unknown apps" page for this app
 *  - installApk(path):  hand a downloaded APK (in the app cache) to the
 *                       system installer through a FileProvider content:// URI
 *
 * Android never installs silently for a normal app: the user always confirms
 * in the system dialog, and Android rejects the APK unless it is signed with
 * the same key as the installed Sleazy Crow (i.e. an official release).
 */
class MainActivity : FlutterActivity() {
    private val channelName = "sleazycrow/installer"

    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        MethodChannel(flutterEngine.dartExecutor.binaryMessenger, channelName)
            .setMethodCallHandler { call, result ->
                when (call.method) {
                    "canInstall" -> result.success(canInstall())
                    "openFastPairSettings" -> {
                        // Deep-link to Google Play services' notification settings,
                        // where the operator turns the "Devices" category OFF (it
                        // holds "Devices within reach" = the Fast Pair half-sheet).
                        // Bench-proven: OFF stops the pop-ups on the Crow-linked
                        // phone while the flood keeps running; ON brings them back.
                        // We use this instead of the GMS Fast-Pair settings activity
                        // because that activity opens a BLACK window when launched by
                        // a third-party app (it only renders inside Google settings).
                        // This notification page renders reliably from any app.
                        // Fallbacks: generic app-notification settings, then Bluetooth.
                        fun tryStart(i: Intent): Boolean = try {
                            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK); startActivity(i); true
                        } catch (e: Exception) { false }
                        val gms = "com.google.android.gms"
                        val opened =
                            tryStart(Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                                .putExtra(Settings.EXTRA_APP_PACKAGE, gms)) ||
                            tryStart(Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                                .putExtra("app_package", gms)
                                .putExtra("app_uid", packageManager.getApplicationInfo(gms, 0).uid)) ||
                            tryStart(Intent(Settings.ACTION_BLUETOOTH_SETTINGS))
                        result.success(opened)
                    }
                    "openGmsAppInfo" -> {
                        // Deep-link to Google Play services' App-info page, where
                        // "Force stop" is one tap. Force-stopping GMS clears its
                        // per-device Fast Pair anti-spam reputation (FastPairCache),
                        // so the operator's OWN repeatedly-tested phone pops again.
                        // Bench-proven: force-stop alone restores pop-ups (~15 s, GMS
                        // + the Nearby scanner auto-revive). An app cannot force-stop
                        // GMS itself (needs a system permission), so we one-tap the
                        // operator to the button. Fallback: generic app settings.
                        fun tryStart(i: Intent): Boolean = try {
                            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK); startActivity(i); true
                        } catch (e: Exception) { false }
                        val opened =
                            tryStart(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                                Uri.parse("package:com.google.android.gms"))) ||
                            tryStart(Intent(Settings.ACTION_APPLICATION_SETTINGS))
                        result.success(opened)
                    }
                    "openInstallSettings" -> {
                        try {
                            val intent = Intent(
                                Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                                Uri.parse("package:$packageName")
                            )
                            startActivity(intent)
                            result.success(true)
                        } catch (e: Exception) {
                            result.error("SETTINGS", e.message, null)
                        }
                    }
                    "installApk" -> {
                        val path = call.argument<String>("path")
                        if (path == null) {
                            result.error("ARGS", "missing path", null); return@setMethodCallHandler
                        }
                        val file = File(path)
                        if (!file.exists()) {
                            result.error("MISSING", "APK not found: $path", null); return@setMethodCallHandler
                        }
                        try {
                            val uri = FileProvider.getUriForFile(
                                this, "$packageName.updates", file
                            )
                            val intent = Intent(Intent.ACTION_VIEW).apply {
                                setDataAndType(uri, "application/vnd.android.package-archive")
                                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                            }
                            startActivity(intent)
                            result.success(true)
                        } catch (e: Exception) {
                            result.error("INSTALL", e.message, null)
                        }
                    }
                    else -> result.notImplemented()
                }
            }
    }

    private fun canInstall(): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
            packageManager.canRequestPackageInstalls()
        else true
}
