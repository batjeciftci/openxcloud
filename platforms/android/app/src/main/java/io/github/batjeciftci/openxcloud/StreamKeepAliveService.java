package io.github.batjeciftci.openxcloud;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

// Lightweight minSdk 21-safe, zero-AndroidX foreground service keeping a live stream process
// alive across brief background transitions on non-AAOS Android devices.
public class StreamKeepAliveService extends Service {
    private static final String TAG = "OpenXCloud";
    // Literal feature string (the PackageManager constant was added in API 23; minSdk is 21).
    private static final String FEATURE_AUTOMOTIVE = "android.hardware.type.automotive";
    private static final String CHANNEL_ID = "openxcloud_stream_keep_alive";
    private static final String CHANNEL_NAME = "Active stream";
    private static final int NOTIFICATION_ID = 1001;
    private static final String ACTION_START = "io.github.batjeciftci.openxcloud.action.KEEP_ALIVE_START";
    private static final String ACTION_STOP = "io.github.batjeciftci.openxcloud.action.KEEP_ALIVE_STOP";

    // Must be called while the Activity is in the foreground. Uses Context.startService() so
    // rapid start->stop sequences on API 26-30 cannot trigger RemoteServiceException, while
    // onStartCommand() still promotes the service via startForeground() cleanly.
    public static boolean start(Context context) {
        if (context == null) return false;
        Context appCtx = context.getApplicationContext();
        if (appCtx == null) appCtx = context;
        if (isAutomotiveContext(appCtx)) return false;
        Intent intent = new Intent(appCtx, StreamKeepAliveService.class);
        intent.setAction(ACTION_START);
        try {
            appCtx.startService(intent);
            return true;
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to start StreamKeepAliveService: " + e.getMessage());
            return false;
        }
    }

    public static void stop(Context context) {
        if (context == null) return;
        Context appCtx = context.getApplicationContext();
        if (appCtx == null) appCtx = context;
        try {
            appCtx.stopService(new Intent(appCtx, StreamKeepAliveService.class));
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to stop StreamKeepAliveService: " + e.getMessage());
        }
    }

    private static boolean isAutomotiveContext(Context context) {
        PackageManager pm = context.getPackageManager();
        return pm != null && pm.hasSystemFeature(FEATURE_AUTOMOTIVE);
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = (intent != null) ? intent.getAction() : null;
        if (ACTION_STOP.equals(action) || isAutomotiveContext(this)) {
            stopForegroundCompat();
            stopSelf();
            return START_NOT_STICKY;
        }
        try {
            Notification notification = buildNotification();
            if (Build.VERSION.SDK_INT >= 29) {
                Api29ForegroundHelper.startForeground(this, NOTIFICATION_ID, notification);
            } else {
                startForeground(NOTIFICATION_ID, notification);
            }
            return START_NOT_STICKY;
        } catch (RuntimeException e) {
            // Never crash on API 31+/33+/34+ if FGS or notification permission is restricted.
            Log.w(TAG, "StreamKeepAliveService startForeground fallback: " + e.getMessage());
            stopSelf();
            return START_NOT_STICKY;
        }
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        stopForegroundCompat();
        stopSelf();
        super.onTaskRemoved(rootIntent);
    }

    @Override
    public void onDestroy() {
        stopForegroundCompat();
        super.onDestroy();
    }

    private void stopForegroundCompat() {
        try {
            if (Build.VERSION.SDK_INT >= 24) {
                Api24StopHelper.stopForeground(this);
            } else {
                stopForegroundLegacy();
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "StreamKeepAliveService stopForeground failed: " + e.getMessage());
        }
    }

    @SuppressWarnings("deprecation")
    private void stopForegroundLegacy() {
        stopForeground(true);
    }

    private Notification buildNotification() {
        Intent launchIntent = new Intent(this, OpenXCloudActivity.class);
        launchIntent.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        int piFlags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= 23) {
            piFlags |= Api23PendingIntentHelper.flagImmutable();
        }
        PendingIntent contentIntent = PendingIntent.getActivity(this, 0, launchIntent, piFlags);
        String title = getString(R.string.app_name);
        String text = getString(R.string.stream_keep_alive_text);
        if (Build.VERSION.SDK_INT >= 26) {
            return Api26Helper.buildNotification(this, CHANNEL_ID, CHANNEL_NAME, title, text,
                    R.drawable.ic_stat_openxcloud, contentIntent);
        }
        return buildLegacyNotification(title, text, contentIntent);
    }

    @SuppressWarnings("deprecation")
    private Notification buildLegacyNotification(String title, String text, PendingIntent contentIntent) {
        Notification.Builder builder = new Notification.Builder(this)
                .setContentTitle(title)
                .setContentText(text)
                .setSmallIcon(R.drawable.ic_stat_openxcloud)
                .setOngoing(true)
                .setPriority(Notification.PRIORITY_LOW);
        if (contentIntent != null) {
            builder.setContentIntent(contentIntent);
        }
        return builder.build();
    }

    // Isolated so API 21-22 ART never resolves PendingIntent.FLAG_IMMUTABLE directly.
    private static final class Api23PendingIntentHelper {
        static int flagImmutable() {
            return PendingIntent.FLAG_IMMUTABLE;
        }
    }

    // Isolated so API 21-23 ART never loads Service.STOP_FOREGROUND_REMOVE.
    private static final class Api24StopHelper {
        static void stopForeground(Service service) {
            service.stopForeground(Service.STOP_FOREGROUND_REMOVE);
        }
    }

    // Isolated so API 21-25 ART never loads NotificationChannel or Notification.Builder(Context, String).
    private static final class Api26Helper {
        static Notification buildNotification(Context context, String channelId, String channelName,
                                              String title, String text, int smallIcon,
                                              PendingIntent contentIntent) {
            NotificationManager nm =
                    (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm != null && nm.getNotificationChannel(channelId) == null) {
                NotificationChannel channel = new NotificationChannel(
                        channelId, channelName, NotificationManager.IMPORTANCE_LOW);
                channel.setSound(null, null);
                channel.enableVibration(false);
                channel.setShowBadge(false);
                nm.createNotificationChannel(channel);
            }
            Notification.Builder builder = new Notification.Builder(context, channelId)
                    .setContentTitle(title)
                    .setContentText(text)
                    .setSmallIcon(smallIcon)
                    .setOngoing(true);
            if (contentIntent != null) {
                builder.setContentIntent(contentIntent);
            }
            return builder.build();
        }
    }

    // Isolated so API 21-28 ART never loads ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK.
    private static final class Api29ForegroundHelper {
        static void startForeground(Service service, int id, Notification notification) {
            service.startForeground(id, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        }
    }
}
