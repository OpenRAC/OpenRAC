// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

package dev.openrac.launcher

import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder
import android.os.PowerManager
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat

/**
 * Keeps the launcher's process running while it sets a game up (a disc's copy, the extractor, the
 * levels), so that the player can leave the launcher, and shows how far it is in a notification.
 * A partial wake lock keeps the CPU on with the screen off, so the work does not stop there.
 * The launcher's UI says what to show (OpenracPlugin.backgroundStatus); the work itself stays where
 * it runs, in the Rust side and the processes it starts.
 */
class SetupService : Service() {
  companion object {
    private const val CHANNEL = "setup"
    private const val ID = 1
    private const val TAG = "OpenRAC"
    /** The longest a set-up may keep the CPU on: Android stops a data-sync service after 6 hours. */
    private const val WAKE_LOCK_MS = 6 * 60 * 60 * 1000L
    @Volatile private var running = false
    @Volatile private var last: android.app.Notification? = null

    /** Shows the status, starting the service the first time (only possible while the launcher is
     *  in front, which it is when a set-up starts). */
    fun show(context: Context, title: String, text: String, percent: Int?) {
      val notification = notification(context, title, text, percent)
      last = notification
      if (running) {
        try {
          NotificationManagerCompat.from(context).notify(ID, notification)
        } catch (e: SecurityException) {
          // Notifications declined: the service still runs, silently.
        }
        return
      }
      val intent = Intent(context, SetupService::class.java)
        .putExtra("title", title).putExtra("text", text).putExtra("percent", percent ?: -1)
      try {
        ContextCompat.startForegroundService(context, intent)
        running = true
      } catch (e: Exception) {
        Log.w(TAG, "cannot keep the set-up running in the background: ${e.message}")
      }
    }

    /** Notifications were just allowed: the running set-up's status shows now, not at its next
     *  change (a foreground service's notification posted without the permission stays hidden). */
    fun refresh(context: Context) {
      val notification = last ?: return
      if (!running) return
      try {
        NotificationManagerCompat.from(context).notify(ID, notification)
      } catch (e: SecurityException) {
        // Still declined.
      }
    }

    fun hide(context: Context) {
      last = null
      if (running) {
        running = false
        context.stopService(Intent(context, SetupService::class.java))
      }
    }

    private fun notification(context: Context, title: String, text: String, percent: Int?) =
      NotificationCompat.Builder(context, channel(context))
        .setSmallIcon(R.drawable.ic_notification)
        .setContentTitle(title)
        .setContentText(text)
        .setProgress(100, percent ?: 0, percent == null)
        .setOngoing(true)
        .setOnlyAlertOnce(true)
        .setSilent(true)
        .setCategory(NotificationCompat.CATEGORY_PROGRESS)
        .setForegroundServiceBehavior(NotificationCompat.FOREGROUND_SERVICE_IMMEDIATE)
        .setContentIntent(
          PendingIntent.getActivity(
            context, 0,
            Intent(context, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
          ),
        )
        .build()

    private fun channel(context: Context): String {
      val manager = context.getSystemService(NotificationManager::class.java)
      if (manager.getNotificationChannel(CHANNEL) == null) {
        manager.createNotificationChannel(
          NotificationChannel(CHANNEL, context.getString(R.string.setup_channel), NotificationManager.IMPORTANCE_LOW),
        )
      }
      return CHANNEL
    }
  }

  /** Held while the service runs: with the screen off the CPU would sleep and the set-up stop. */
  private var wakeLock: PowerManager.WakeLock? = null

  override fun onBind(intent: Intent?): IBinder? = null

  private fun holdCpu() {
    if (wakeLock?.isHeld == true) return
    // Released when the service stops; the timeout is only a guard against a lock left behind.
    wakeLock = getSystemService(PowerManager::class.java)
      .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "OpenRAC:setup")
      .apply {
        setReferenceCounted(false)
        acquire(WAKE_LOCK_MS)
      }
  }

  private fun releaseCpu() {
    wakeLock?.takeIf { it.isHeld }?.release()
    wakeLock = null
  }

  override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
    val percent = intent?.getIntExtra("percent", -1)?.takeIf { it >= 0 }
    val title = intent?.getStringExtra("title") ?: applicationInfo.loadLabel(packageManager).toString()
    val notification = notification(this, title, intent?.getStringExtra("text") ?: "", percent)
    try {
      ServiceCompat.startForeground(this, ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
      holdCpu()
    } catch (e: Exception) {
      Log.w(TAG, "cannot keep the set-up running in the background: ${e.message}")
      running = false
      stopSelf()
    }
    // Not restarted if Android stops the process: the set-up it carried is gone with it.
    return START_NOT_STICKY
  }

  override fun onTimeout(startId: Int, fgsType: Int) {
    // Android 15's limit on data-sync services: stop as it asks, the set-up runs on in front.
    running = false
    releaseCpu()
    stopSelf()
  }

  override fun onDestroy() {
    running = false
    releaseCpu()
    super.onDestroy()
  }
}
