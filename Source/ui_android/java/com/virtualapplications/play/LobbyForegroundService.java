package com.virtualapplications.play;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

import androidx.annotation.Nullable;
import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;

/**
 * Lightweight foreground service active while connected to the GSD Lobby so Android
 * does not freeze or reset the lobby TCP/WebSocket connection when switching apps.
 */
public class LobbyForegroundService extends Service
{
	private static final String CHANNEL_ID = "gsd_lobby_connection";
	private static final int NOTIFICATION_ID = 4246;
	private static final String EXTRA_STATUS_TEXT = "status_text";

	public static void startOrUpdate(Context context, String statusText)
	{
		if(context == null) return;
		try
		{
			Intent intent = new Intent(context.getApplicationContext(), LobbyForegroundService.class);
			intent.putExtra(EXTRA_STATUS_TEXT, statusText != null ? statusText : "Connected to GSD Lobby");
			ContextCompat.startForegroundService(context.getApplicationContext(), intent);
		}
		catch(Exception e)
		{
			Log.w(Constants.TAG, "LobbyForegroundService: startOrUpdate failed: " + e);
		}
	}

	public static void stop(Context context)
	{
		if(context == null) return;
		try
		{
			Intent intent = new Intent(context.getApplicationContext(), LobbyForegroundService.class);
			context.getApplicationContext().stopService(intent);
		}
		catch(Exception ignored)
		{
		}
	}

	@Override
	public void onCreate()
	{
		super.onCreate();
		ensureNotificationChannel();
	}

	@Override
	public int onStartCommand(Intent intent, int flags, int startId)
	{
		String statusText = (intent != null) ? intent.getStringExtra(EXTRA_STATUS_TEXT) : null;
		if(statusText == null || statusText.isEmpty())
		{
			statusText = "Connected to GSD Lobby";
		}

		Notification notification = buildNotification(statusText);
		try
		{
			if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
			{
				startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
			}
			else
			{
				startForeground(NOTIFICATION_ID, notification);
			}
		}
		catch(Exception e)
		{
			Log.w(Constants.TAG, "LobbyForegroundService: startForeground failed: " + e);
			stopSelf();
			return START_NOT_STICKY;
		}
		return START_NOT_STICKY;
	}

	@Override
	public void onTaskRemoved(Intent rootIntent)
	{
		stopSelf();
		super.onTaskRemoved(rootIntent);
	}

	@Override
	public void onDestroy()
	{
		stopForeground(true);
		super.onDestroy();
	}

	@Nullable
	@Override
	public IBinder onBind(Intent intent)
	{
		return null;
	}

	private void ensureNotificationChannel()
	{
		if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
		{
			NotificationManager nm = getSystemService(NotificationManager.class);
			if(nm != null && nm.getNotificationChannel(CHANNEL_ID) == null)
			{
				NotificationChannel channel = new NotificationChannel(
						CHANNEL_ID,
						"GSD Lobby Connection",
						NotificationManager.IMPORTANCE_LOW
				);
				channel.setDescription("Keeps your GSD Lobby connection active while switching apps");
				channel.setShowBadge(false);
				nm.createNotificationChannel(channel);
			}
		}
	}

	private Notification buildNotification(String statusText)
	{
		Intent openIntent = new Intent(this, LobbyActivity.class);
		openIntent.addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
		int pendingFlags = PendingIntent.FLAG_UPDATE_CURRENT;
		if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
		{
			pendingFlags |= PendingIntent.FLAG_IMMUTABLE;
		}
		PendingIntent contentIntent = PendingIntent.getActivity(this, 0, openIntent, pendingFlags);

		return new NotificationCompat.Builder(this, CHANNEL_ID)
				.setSmallIcon(R.drawable.ic_launcher)
				.setContentTitle("Play! GSD Lobby")
				.setContentText(statusText)
				.setOngoing(true)
				.setSilent(true)
				.setCategory(NotificationCompat.CATEGORY_SERVICE)
				.setPriority(NotificationCompat.PRIORITY_LOW)
				.setContentIntent(contentIntent)
				.build();
	}
}
