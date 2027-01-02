package com.virtualapplications.play;

import android.Manifest;
import android.annotation.SuppressLint;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.UriPermission;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.webkit.JavascriptInterface;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import androidx.appcompat.app.AppCompatActivity;
import androidx.appcompat.widget.Toolbar;
import androidx.core.app.ActivityCompat;
import androidx.core.content.ContextCompat;
import androidx.core.content.FileProvider;
import androidx.documentfile.provider.DocumentFile;
import androidx.preference.PreferenceManager;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import io.socket.client.Ack;
import io.socket.client.IO;
import io.socket.client.Manager;
import io.socket.client.Socket;

public class LobbyActivity extends AppCompatActivity
{
	private static final int REQUEST_PICK_ROM_FOLDER = 0xC0DE;
	private static final int REQUEST_POST_NOTIFICATIONS = 0xC0DF;
	private static final int REQUEST_IMPORT_REPLAY = 0xC0E1;
	private static final long REPLAY_MAX_IMPORT_BYTES = 64L * 1024L * 1024L;
	private static final String GITHUB_REPO = "cmlchung/gsd-lobby-client";
	private static final String GITHUB_LATEST_RELEASE_API = "https://api.github.com/repos/" + GITHUB_REPO + "/releases/latest";
	private static final String GITHUB_RELEASE_DOWNLOAD_PREFIX = "https://github.com/" + GITHUB_REPO + "/releases/download/";
	private static final long UPDATE_MAX_APK_BYTES = 100L * 1024L * 1024L;
	private static final String HD_PACK_GITHUB_REPO = "cmlchung/gsd-hd-pack";
	private static final String HD_PACK_LATEST_RELEASE_API = "https://api.github.com/repos/" + HD_PACK_GITHUB_REPO + "/releases/latest";
	private static final String HD_PACK_RELEASE_DOWNLOAD_PREFIX = "https://github.com/" + HD_PACK_GITHUB_REPO + "/releases/download/";
	private static final long HD_PACK_MAX_BYTES = 1024L * 1024L * 1024L;
	private static final long HD_PACK_MAX_EXTRACTED_BYTES = 2L * 1024L * 1024L * 1024L;
	private static final int HD_PACK_MAX_FILES = 5000;
	private static final String PREF_LOBBY_NAME = "gsd_lobby_name";
	private static final String PREF_LOBBY_IP = "gsd_lobby_ip";
	private static final String PREF_LOBBY_GAME = "gsd_lobby_game";
	private static final String PREF_LOBBY_SAVE_REPLAYS = "gsd_lobby_save_replays";
	private static final String PREF_LOBBY_MAX_REPLAYS = "gsd_lobby_max_replays";
	private static final boolean DEFAULT_SAVE_REPLAYS = false;
	private static final int DEFAULT_MAX_REPLAYS = 20;

	private static final Pattern IPV4_PATTERN = Pattern.compile(
			"^((25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\.){3}(25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)$"
	);

	private WebView webView;
	private Socket socket;
	private LobbyP2PProber p2pProber;
	private final ExecutorService executor = Executors.newSingleThreadExecutor();
	private final ExecutorService updateExecutor = Executors.newSingleThreadExecutor();
	private final Object updateLock = new Object();
	private volatile JSONObject availableUpdate = null;
	private volatile boolean updateBusy = false;
	private volatile File pendingInstallApk = null;
	private final Object texPackLock = new Object();
	private volatile JSONObject latestTexPack = null;
	private volatile boolean texPackBusy = false;

	private volatile boolean destroyed = false;
	private volatile boolean inForeground = false;
	private volatile boolean userWantsConnection = false;
	private volatile boolean hasConnectedOnce = false;
	private volatile boolean reconnectOnResume = false;
	private boolean askedNotificationPermission = false;
	private volatile String lastNotificationText = null;
	private volatile String desiredGame = LobbyRomUtils.DEFAULT_GAME;
	private volatile String desiredRomHash = null;
	private volatile String currentRoomId = null;
	private volatile String connectedGame = null;
	private volatile String selectedGame = LobbyRomUtils.DEFAULT_GAME;
	private volatile String romHash = null;
	private volatile String playVersion = "unknown";
	private volatile Integer p2pSelfSlot = null;
	private volatile int lastDamageLevel = LobbyRomUtils.DEFAULT_DAMAGE_LEVEL;
	private volatile int lastTimer = LobbyRomUtils.DEFAULT_TIMER;
	private volatile JSONArray roomsData = new JSONArray();

	// Arcade Queue localhost UDP control bridge <-> running EmulatorActivity
	private final Object queueCtrlLock = new Object();
	private DatagramSocket queueCtrlSocket = null;
	private volatile int queueCtrlPort = 0;
	private volatile String queueCtrlToken = "";
	private volatile InetSocketAddress queueCtrlPeer = null;
	private volatile String queueCurrentMode = null;
	private volatile int queueCurrentSlot = 1;
	private volatile String queueCurrentGame = null;
	private volatile String lastLaunchedLobbyGame = null;
	private volatile boolean lastLaunchModifiedBackupRam = false;
	private volatile long queueSenderId = 0;
	private volatile JSONObject lastQueueAssign = null;
	private volatile boolean queueSnapArmed = false;
	private volatile String queueSnapArmBaseId = null;
	private volatile String queueSnapUploadPath = null;
	private volatile String queueSnapSocketId = null;
	private volatile String queueCachedBaseId = null;
	private final Object queueBaseLock = new Object();
	private volatile String pendingSpectateCmd = null;
	private volatile String selfMemberId = null;
	private volatile String lastSpectateMetaPayload = "";
	private volatile boolean queueCtrlRunning = false;
	private Thread queueCtrlThread = null;

	@SuppressLint("SetJavaScriptEnabled")
	@Override
	protected void onCreate(Bundle savedInstanceState)
	{
		super.onCreate(savedInstanceState);
		ThemeManager.applyTheme(this, null);
		setContentView(R.layout.activity_lobby);

		Toolbar toolbar = findViewById(R.id.lobby_toolbar);
		setSupportActionBar(toolbar);
		if(getSupportActionBar() != null)
		{
			getSupportActionBar().setTitle(R.string.main_menu_lobby);
			getSupportActionBar().setDisplayHomeAsUpEnabled(true);
		}
		toolbar.setNavigationOnClickListener(v -> onBackPressed());

		playVersion = safePlayVersion();
		p2pProber = new LobbyP2PProber(this::onP2PProbeUpdate);

		webView = findViewById(R.id.lobby_webview);
		webView.setBackgroundColor(Color.parseColor("#12151c"));
		WebSettings settings = webView.getSettings();
		settings.setJavaScriptEnabled(true);
		settings.setDomStorageEnabled(true);
		settings.setAllowFileAccess(false);
		settings.setAllowContentAccess(false);
		settings.setAllowFileAccessFromFileURLs(false);
		settings.setAllowUniversalAccessFromFileURLs(false);
		settings.setGeolocationEnabled(false);
		settings.setSaveFormData(false);
		settings.setBuiltInZoomControls(false);
		settings.setDisplayZoomControls(false);

		final String allowedAssetPrefix = "file:///android_asset/lobby/";
		final String allowedEntryUrl = "file:///android_asset/lobby/index.html";
		webView.setWebViewClient(new WebViewClient()
		{
			private boolean isAllowedLobbyAssetUrl(String url)
			{
				if(url == null || !url.startsWith(allowedAssetPrefix)) return false;
				if(url.contains("..") || url.contains("\\")) return false;
				return true;
			}

			@Override
			public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request)
			{
				String url = (request != null && request.getUrl() != null) ? request.getUrl().toString() : null;
				return !allowedEntryUrl.equals(url);
			}

			@Override
			@SuppressWarnings("deprecation")
			public boolean shouldOverrideUrlLoading(WebView view, String url)
			{
				return !allowedEntryUrl.equals(url);
			}

			@Override
			public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request)
			{
				String url = (request != null && request.getUrl() != null) ? request.getUrl().toString() : null;
				if(!isAllowedLobbyAssetUrl(url))
				{
					return new WebResourceResponse(
							"text/plain",
							"utf-8",
							403,
							"Forbidden",
							null,
							new ByteArrayInputStream(new byte[0])
					);
				}
				return super.shouldInterceptRequest(view, request);
			}
		});
		webView.addJavascriptInterface(new AndroidLobbyBridge(), "AndroidLobby");
		webView.loadUrl(allowedEntryUrl);
	}

	private void clearLobbyLaunchStateIfIdle()
	{
		if(EmulatorActivity.isRunning()) return;
		final String gameToReset;
		final boolean resetBackupRam;
		synchronized(queueCtrlLock)
		{
			if(EmulatorActivity.isRunning() || lastLaunchedLobbyGame == null) return;
			gameToReset = lastLaunchedLobbyGame;
			resetBackupRam = lastLaunchModifiedBackupRam;
			lastLaunchedLobbyGame = null;
			lastLaunchModifiedBackupRam = false;
		}
		try
		{
			SettingsManager.setPreferenceString("ps2.arcade.ethernet.target", "");
			SettingsManager.setPreferenceBoolean("ps2.arcade.ethernet.standby", false);
			SettingsManager.setPreferenceInteger("ps2.arcade.lobby.ctrlport", 0);
			SettingsManager.setPreferenceString("ps2.arcade.lobby.ctrltoken", "");
			SettingsManager.setPreferenceString("ps2.arcade.lobby.names", "");
			SettingsManager.setPreferenceInteger("ps2.arcade.lockstep.delay", 0);
			SettingsManager.setPreferenceString("ps2.arcade.replay.playpath", "");
			SettingsManager.save();
			if(resetBackupRam)
			{
				LobbyRomUtils.restoreBackupRam(gameToReset);
			}
		}
		catch(Exception ignored)
		{
		}
	}

	@Override
	protected void onResume()
	{
		super.onResume();
		inForeground = true;
		if(!destroyed && !EmulatorActivity.isRunning() && (queueCurrentGame != null || lastLaunchedLobbyGame != null))
		{
			executor.execute(() -> {
				if(destroyed || EmulatorActivity.isRunning()) return;
				clearLobbyLaunchStateIfIdle();
				if(queueCurrentGame == null) return;
				long sid;
				synchronized(queueCtrlLock)
				{
					queueCtrlPeer = null;
					queueCurrentMode = null;
					queueCurrentGame = null;
					sid = queueSenderId;
					queueSenderId = 0;
				}
				emitQueueClientState("closed", sid);
				emitStatusText("Play! closed");
			});
		}
		if(userWantsConnection && !destroyed)
		{
			executor.execute(() -> {
				if(destroyed || !userWantsConnection || !inForeground) return;
				Socket s = socket;
				if(reconnectOnResume || s == null || !s.connected())
				{
					reconnectOnResume = false;
					openSocket(desiredGame, desiredRomHash, true);
				}
			});
		}
	}

	@Override
	protected void onPause()
	{
		inForeground = false;
		super.onPause();
	}

	@Override
	protected void onDestroy()
	{
		destroyed = true;
		userWantsConnection = false;
		reconnectOnResume = false;
		stopForegroundNotification();
		if(p2pProber != null)
		{
			p2pProber.stop();
		}
		stopQueueControl();
		clearLobbyLaunchStateIfIdle();
		disconnectSocketInternal();
		executor.shutdownNow();
		updateExecutor.shutdownNow();
		if(webView != null)
		{
			webView.destroy();
		}
		super.onDestroy();
	}

	@Override
	protected void onActivityResult(int requestCode, int resultCode, Intent data)
	{
		super.onActivityResult(requestCode, resultCode, data);
		if(requestCode == REQUEST_PICK_ROM_FOLDER && resultCode == RESULT_OK && data != null)
		{
			Uri folderUri = data.getData();
			if(folderUri != null)
			{
				try
				{
					getContentResolver().takePersistableUriPermission(folderUri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
				}
				catch(Exception e)
				{
					Log.w(Constants.TAG, "LobbyActivity: Failed to persist folder URI permission: " + e);
				}
				rescanArcadeRomsAsync();
			}
		}
		else if(requestCode == REQUEST_IMPORT_REPLAY && resultCode == RESULT_OK && data != null)
		{
			Uri fileUri = data.getData();
			if(fileUri != null)
			{
				importReplayFromUriAsync(fileUri);
			}
		}
	}

	private void rescanArcadeRomsAsync()
	{
		executor.execute(() -> {
			BootablesInterop.clearArcadeRomFiles();
			List<UriPermission> uriPermissions = getContentResolver().getPersistedUriPermissions();
			for(UriPermission perm : uriPermissions)
			{
				DocumentFile folderDoc = DocumentFile.fromTreeUri(this, perm.getUri());
				String rootPrefix = (folderDoc != null && folderDoc.getName() != null) ? (folderDoc.getName() + "/") : "";
				scanContentFolder(folderDoc, rootPrefix);
			}
			BootablesInterop.registerArcadeMachines();

			String game = selectedGame != null ? selectedGame : LobbyRomUtils.DEFAULT_GAME;
			JSONObject info = buildRomInfo(game);
			emitUi("rom_info", info);
		});
	}

	private void scanContentFolder(DocumentFile folderDoc, String relativePrefix)
	{
		if(folderDoc == null) return;
		for(DocumentFile fileDoc : folderDoc.listFiles())
		{
			try
			{
				String name = fileDoc.getName();
				if(fileDoc.isDirectory())
				{
					String nextPrefix = (name != null) ? (relativePrefix + name + "/") : relativePrefix;
					scanContentFolder(fileDoc, nextPrefix);
				}
				else if(name != null)
				{
					BootablesInterop.registerArcadeRomFile(relativePrefix + name, fileDoc.getUri().toString());
				}
			}
			catch(Exception ignored)
			{
			}
		}
	}

	private String safePlayVersion()
	{
		try
		{
			if(BuildConfig.VERSION_NAME != null && !BuildConfig.VERSION_NAME.isEmpty())
			{
				return BuildConfig.VERSION_NAME;
			}
			String v = NativeInterop.getPlayVersion();
			return (v != null && !v.isEmpty()) ? v : "unknown";
		}
		catch(Throwable t)
		{
			return "unknown";
		}
	}

	private void emitUi(String eventName, JSONObject payload)
	{
		if(destroyed || webView == null) return;
		String jsonPayload = (payload != null ? payload.toString() : "{}")
				.replace("\u2028", "\\u2028")
				.replace("\u2029", "\\u2029")
				.replace("</", "<\\/");
		String js = "window.__gsdOnEvent(" + JSONObject.quote(eventName) + "," + jsonPayload + ");";
		runOnUiThread(() -> {
			if(!destroyed && webView != null)
			{
				webView.evaluateJavascript(js, null);
			}
		});
	}

	private void showDialog(String title, String message, boolean isError)
	{
		try
		{
			JSONObject obj = new JSONObject();
			obj.put("title", title);
			obj.put("message", message);
			obj.put("isError", isError);
			emitUi("dialog", obj);
		}
		catch(Exception ignored)
		{
		}
	}

	private JSONObject buildRomInfo(String gameId)
	{
		JSONObject obj = new JSONObject();
		try
		{
			String g = LobbyRomUtils.isSupportedGame(gameId) ? gameId : LobbyRomUtils.DEFAULT_GAME;
			selectedGame = g;
			List<String> missing = LobbyRomUtils.getMissingRomFiles(g);
			boolean usesHash = LobbyRomUtils.usesRomHash(g);
			String hash = usesHash ? LobbyRomUtils.getRomHashSafe(this, g) : null;
			romHash = hash;

			obj.put("gameId", g);
			obj.put("usesHash", usesHash);
			obj.put("romHash", hash == null ? JSONObject.NULL : hash);
			obj.put("missingFiles", new JSONArray(missing));
		}
		catch(Exception ignored)
		{
		}
		return obj;
	}

	private void onP2PProbeUpdate(String roomId, JSONObject bySlot, JSONObject reportById)
	{
		Socket s = socket;
		if(s != null && s.connected())
		{
			try
			{
				JSONObject payload = new JSONObject();
				payload.put("roomId", roomId);
				payload.put("rtts", reportById);
				s.emit("p2p_rtts", payload);
			}
			catch(Exception ignored)
			{
			}
		}
		if(roomId.equals(currentRoomId))
		{
			try
			{
				JSONObject ui = new JSONObject();
				ui.put("roomId", roomId);
				ui.put("bySlot", bySlot);
				if(p2pSelfSlot != null)
				{
					ui.put("selfSlot", p2pSelfSlot.intValue());
				}
				emitUi("p2p_status", ui);
			}
			catch(Exception ignored)
			{
			}
		}
	}

	private synchronized void disconnectSocketInternal()
	{
		if(socket != null)
		{
			try
			{
				socket.off();
				if(socket.io() != null) socket.io().off();
				socket.disconnect();
				socket.close();
			}
			catch(Exception ignored)
			{
			}
			socket = null;
		}
	}

	private static boolean isValidIpLiteral(String ip)
	{
		if(ip == null || ip.isEmpty()) return false;
		if(IPV4_PATTERN.matcher(ip).matches()) return true;
		// Basic IPv6 literal check (contains ':' and only hex digits/colons/dots)
		if(ip.contains(":"))
		{
			for(int i = 0; i < ip.length(); i++)
			{
				char c = ip.charAt(i);
				boolean ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == ':' || c == '.';
				if(!ok) return false;
			}
			return true;
		}
		return false;
	}

	private static boolean isValidIpOrIpPort(String entry)
	{
		if(entry == null || entry.isEmpty()) return false;
		if(isValidIpLiteral(entry)) return true;
		LobbyP2PProber.HostPort hp = LobbyP2PProber.parseTargetHostPort(entry);
		return hp.port != null && isValidIpLiteral(hp.host);
	}

	private static void validateTargets(String targets) throws IllegalArgumentException
	{
		if(targets == null || targets.trim().isEmpty())
		{
			throw new IllegalArgumentException("Invalid targets: empty");
		}
		for(String part : targets.split(","))
		{
			if(!isValidIpOrIpPort(part.trim()))
			{
				throw new IllegalArgumentException("Invalid target IP/Port: " + part);
			}
		}
	}

	private static String sanitizeDelaySteps(Object raw)
	{
		if(!(raw instanceof String)) return null;
		String str = (String)raw;
		StringBuilder out = new StringBuilder();
		for(String part : str.split(","))
		{
			part = part.trim();
			if(part.isEmpty()) continue;
			String[] pieces = part.split(":");
			if(pieces.length != 2) return null;
			try
			{
				int rtt = Integer.parseInt(pieces[0]);
				int delay = Integer.parseInt(pieces[1]);
				if(rtt < 0 || rtt > 5000 || delay < 2 || delay > 24) return null;
				if(out.length() > 0) out.append(',');
				out.append(rtt).append(':').append(delay);
			}
			catch(NumberFormatException e)
			{
				return null;
			}
		}
		return out.toString();
	}

	private JSONObject findRoomById(String roomId)
	{
		if(roomId == null) return null;
		JSONArray arr = roomsData;
		for(int i = 0; i < arr.length(); i++)
		{
			JSONObject r = arr.optJSONObject(i);
			if(r != null && roomId.equals(r.optString("id")))
			{
				return r;
			}
		}
		return null;
	}

	private void handleLaunchGame(JSONObject data)
	{
		executor.execute(() -> {
			try
			{
				p2pProber.stop();
				if(data == null)
				{
					throw new IllegalArgumentException("Malformed launch payload");
				}
				int slot = data.getInt("slot");
				String targets = data.getString("targets");
				validateTargets(targets);

				JSONObject activeRoom = findRoomById(currentRoomId);
				int roomSize = data.has("maxPlayers") && !data.isNull("maxPlayers")
						? data.getInt("maxPlayers")
						: (activeRoom != null && activeRoom.has("maxPlayers")
						? activeRoom.optInt("maxPlayers", targets.split(",").length + 1)
						: targets.split(",").length + 1);

				String gameId = data.optString("game", "");
				if(gameId.isEmpty()) gameId = connectedGame != null ? connectedGame : selectedGame;
				if(!LobbyRomUtils.isSupportedGame(gameId)) gameId = LobbyRomUtils.DEFAULT_GAME;

				int damageLevel = data.has("damageLevel") && !data.isNull("damageLevel")
						? data.getInt("damageLevel")
						: (activeRoom != null ? activeRoom.optInt("damageLevel", lastDamageLevel) : lastDamageLevel);

				int timer = data.has("timer") && !data.isNull("timer")
						? data.getInt("timer")
						: (activeRoom != null ? activeRoom.optInt("timer", lastTimer) : lastTimer);

				String expectedHash = data.optString("romHash", "");
				if(expectedHash.isEmpty() && activeRoom != null)
				{
					expectedHash = activeRoom.optString("romHash", "");
				}

				List<String> missing = LobbyRomUtils.getMissingRomFiles(gameId);
				if(!missing.isEmpty())
				{
					StringBuilder sb = new StringBuilder("Missing required files for ").append(gameId).append(":\n\n");
					for(String m : missing) sb.append("- ").append(m).append("\n");
					throw new IllegalStateException(sb.toString());
				}

				if(LobbyRomUtils.usesRomHash(gameId) && !expectedHash.isEmpty())
				{
					String actualHash = LobbyRomUtils.computeRomHash(this, gameId);
					if(!expectedHash.equals(actualHash))
					{
						throw new IllegalStateException(
								"ROM mismatch before launch (room uses " + expectedHash + ", yours is " + actualHash + ")."
						);
					}
				}

				int lockstepDelay = Math.max(0, Math.min(24, data.optInt("lockstepDelay", 0)));
				Integer rollbackFrames = (data.has("rollbackFrames") && !data.isNull("rollbackFrames"))
						? Math.max(0, Math.min(8, data.optInt("rollbackFrames", 0)))
						: null;
				String delaySteps = sanitizeDelaySteps(data.opt("delaySteps"));

				LobbyRomUtils.copyPatchedBackupRam(this, slot, roomSize, gameId, damageLevel, timer);

				String[] normalSeats = new String[]{"", "", "", ""};
				boolean hasNormalNames = false;
				if(activeRoom != null)
				{
					JSONArray playersArr = activeRoom.optJSONArray("players");
					if(playersArr != null)
					{
						for(int i = 0; i < playersArr.length(); i++)
						{
							JSONObject p = playersArr.optJSONObject(i);
							if(p == null) continue;
							int pSlot = p.optInt("slot", i + 1);
							if(pSlot >= 1 && pSlot <= 4)
							{
								String nm = encodeMetaField(p.optString("name", ""));
								normalSeats[pSlot - 1] = nm;
								if(!nm.isEmpty()) hasNormalNames = true;
							}
						}
					}
				}
				String normalNamesPref = hasNormalNames
						? (normalSeats[0] + "|" + normalSeats[1] + "|" + normalSeats[2] + "|" + normalSeats[3])
						: "";

				SettingsManager.setPreferenceString("ps2.arcade.ethernet.target", targets);
				SettingsManager.setPreferenceBoolean("ps2.arcade.ethernet.standby", false);
				SettingsManager.setPreferenceInteger("ps2.arcade.lobby.ctrlport", 0);
				SettingsManager.setPreferenceString("ps2.arcade.lobby.ctrltoken", "");
				SettingsManager.setPreferenceString("ps2.arcade.lobby.names", normalNamesPref);
				SettingsManager.setPreferenceInteger("ps2.arcade.lockstep.delay", lockstepDelay);
				if(rollbackFrames != null)
				{
					SettingsManager.setPreferenceInteger("ps2.arcade.rollback.frames", rollbackFrames);
				}
				if(delaySteps != null)
				{
					SettingsManager.setPreferenceString("ps2.arcade.lockstep.steps", delaySteps);
				}
				applyReplaySavePrefs(gameId, expectedHash != null && !expectedHash.isEmpty() ? expectedHash : (romHash != null ? romHash : ""));
				SettingsManager.save();
				synchronized(queueCtrlLock)
				{
					lastLaunchedLobbyGame = gameId;
					lastLaunchModifiedBackupRam = true;
				}

				JSONObject statusObj = new JSONObject();
				statusObj.put("text", "Launching " + gameId + " (D" + damageLevel + "/" + timer + "s) as P" + slot + " -> " + targets);
				emitUi("status", statusObj);

				final String arcadeDef = gameId + ".arcadedef";
				runOnUiThread(() -> {
					if(!destroyed)
					{
						VirtualMachineManager.launchGame(LobbyActivity.this, arcadeDef, null);
					}
				});
			}
			catch(Exception e)
			{
				showDialog("Launch Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				try
				{
					JSONObject st = new JSONObject();
					st.put("text", "Launch failed");
					emitUi("status", st);
				}
				catch(Exception ignored)
				{
				}
			}
		});
	}

	private void ensureQueueControlSocket() throws Exception
	{
		synchronized(queueCtrlLock)
		{
			if(queueCtrlSocket != null && !queueCtrlSocket.isClosed())
			{
				return;
			}
			DatagramSocket ds = new DatagramSocket(0, InetAddress.getByName("127.0.0.1"));
			ds.setSoTimeout(250);
			byte[] rnd = new byte[8];
			new SecureRandom().nextBytes(rnd);
			StringBuilder hex = new StringBuilder(16);
			for(byte b : rnd) hex.append(String.format("%02x", b & 0xFF));
			queueCtrlSocket = ds;
			queueCtrlPort = ds.getLocalPort();
			queueCtrlToken = hex.toString();
			queueCtrlRunning = true;
			queueCtrlThread = new Thread(this::queueControlRxLoop, "QueueCtrlRx");
			queueCtrlThread.setDaemon(true);
			queueCtrlThread.start();
		}
	}

	private void stopQueueControl()
	{
		DatagramSocket ds;
		synchronized(queueCtrlLock)
		{
			queueCtrlRunning = false;
			ds = queueCtrlSocket;
			queueCtrlSocket = null;
			queueCtrlPort = 0;
			queueCtrlToken = "";
			queueCtrlPeer = null;
			queueCurrentMode = null;
			queueCurrentGame = null;
			queueSenderId = 0;
			lastQueueAssign = null;
			queueSnapArmed = false;
			queueSnapArmBaseId = null;
			queueSnapUploadPath = null;
			queueSnapSocketId = null;
			queueCachedBaseId = null;
			pendingSpectateCmd = null;
		}
		if(ds != null)
		{
			try { ds.close(); } catch(Exception ignored) {}
		}
	}

	private boolean sendQueueControlCmd(String cmd)
	{
		DatagramSocket ds;
		InetSocketAddress peer;
		String tok;
		synchronized(queueCtrlLock)
		{
			ds = queueCtrlSocket;
			peer = queueCtrlPeer;
			tok = queueCtrlToken;
		}
		if(ds == null || ds.isClosed() || peer == null || tok == null || tok.isEmpty())
		{
			return false;
		}
		try
		{
			byte[] bytes = (tok + " " + cmd).getBytes(StandardCharsets.UTF_8);
			DatagramPacket pkt = new DatagramPacket(bytes, bytes.length, peer);
			ds.send(pkt);
			return true;
		}
		catch(Exception ignored)
		{
			return false;
		}
	}

	private void queueControlRxLoop()
	{
		byte[] buf = new byte[1024];
		while(queueCtrlRunning && !destroyed)
		{
			DatagramSocket ds;
			String tok;
			synchronized(queueCtrlLock)
			{
				ds = queueCtrlSocket;
				tok = queueCtrlToken;
			}
			if(ds == null || ds.isClosed()) break;
			try
			{
				DatagramPacket pkt = new DatagramPacket(buf, buf.length);
				ds.receive(pkt);
				if(pkt.getAddress() == null || !pkt.getAddress().isLoopbackAddress()) continue;
				String text = new String(pkt.getData(), pkt.getOffset(), pkt.getLength(), StandardCharsets.UTF_8).trim();
				int sp = text.indexOf(' ');
				if(sp <= 0) continue;
				String gotTok = text.substring(0, sp);
				if(!gotTok.equals(tok)) continue;
				queueCtrlPeer = new InetSocketAddress(pkt.getAddress(), pkt.getPort());
				handleQueueControlEvent(text.substring(sp + 1));
			}
			catch(SocketTimeoutException ignored)
			{
			}
			catch(Exception e)
			{
				if(!queueCtrlRunning) break;
			}
		}
	}

	private void emitQueueClientState(String st, long senderId)
	{
		if("closed".equals(st) || "booting".equals(st))
		{
			synchronized(queueBaseLock)
			{
				queueCachedBaseId = null;
			}
		}
		Socket s = socket;
		if(s != null && s.connected() && currentRoomId != null)
		{
			try
			{
				JSONObject obj = new JSONObject();
				obj.put("state", st);
				obj.put("senderId", senderId);
				s.emit("queue_client_state", obj);
			}
			catch(Exception ignored) {}
		}
	}

	private void emitQueueMatchResult(String result, long senderId)
	{
		Socket s = socket;
		if(s != null && s.connected() && currentRoomId != null)
		{
			try
			{
				JSONObject obj = new JSONObject();
				obj.put("result", result);
				obj.put("senderId", senderId);
				s.emit("match_result", obj);
			}
			catch(Exception ignored) {}
		}
	}

	private void emitStatusText(String text)
	{
		try
		{
			JSONObject st = new JSONObject();
			st.put("text", text);
			emitUi("status", st);
		}
		catch(Exception ignored) {}
	}

	private void handleQueueControlEvent(String ev)
	{
		String[] tokens = ev.trim().split("\\s+");
		if(tokens.length == 0) return;
		String kind = tokens[0];
		Map<String, String> kv = new HashMap<>();
		for(int i = 1; i < tokens.length; i++)
		{
			int eq = tokens[i].indexOf('=');
			if(eq > 0) kv.put(tokens[i].substring(0, eq), tokens[i].substring(eq + 1));
		}

		long sid = 0;
		if(kv.containsKey("senderId"))
		{
			try { sid = Long.parseLong(kv.get("senderId"), 16); } catch(Exception ignored) {}
		}
		if(sid > 0) queueSenderId = sid;

		if("HELLO".equals(kind))
		{
			emitQueueClientState("booting", sid);
			if(queueSnapArmed) sendQueueControlCmd(formatSnapArmCmd());
			String meta = lastSpectateMetaPayload;
			if(meta != null && !meta.isEmpty()) sendQueueControlCmd("SPECTATE_META " + meta);
		}
		else if("ATTRACT_READY".equals(kind))
		{
			boolean isSb = "1".equals(kv.get("standby"));
			emitQueueClientState(isSb ? "standby" : "active", sid);
			if(isSb)
			{
				emitStatusText("Standby Ready — waiting to spectate or play");
				String meta = lastSpectateMetaPayload;
				if(meta != null && !meta.isEmpty()) sendQueueControlCmd("SPECTATE_META " + meta);
				String pending = pendingSpectateCmd;
				if(pending != null)
				{
					pendingSpectateCmd = null;
					sendQueueControlCmd(pending);
				}
			}
			else
			{
				if(queueSnapArmed) sendQueueControlCmd(formatSnapArmCmd());
				String meta = lastSpectateMetaPayload;
				if(meta != null && !meta.isEmpty()) sendQueueControlCmd("SPECTATE_META " + meta);
			}
		}
		else if("ACTIVE".equals(kind))
		{
			pendingSpectateCmd = null;
			String slot = kv.containsKey("slot") ? kv.get("slot") : "?";
			emitQueueClientState("active", sid);
			emitStatusText("Active in Cab " + slot + " — press Start to challenge!");
			if(queueSnapArmed) sendQueueControlCmd(formatSnapArmCmd());
			String meta = lastSpectateMetaPayload;
			if(meta != null && !meta.isEmpty()) sendQueueControlCmd("SPECTATE_META " + meta);
		}
		else if("STANDBY_READY".equals(kind))
		{
			emitQueueClientState("standby", sid);
			emitStatusText("Standby Ready — waiting to spectate or play");
			String meta = lastSpectateMetaPayload;
			if(meta != null && !meta.isEmpty()) sendQueueControlCmd("SPECTATE_META " + meta);
			String pending = pendingSpectateCmd;
			if(pending != null)
			{
				pendingSpectateCmd = null;
				sendQueueControlCmd(pending);
			}
		}
		else if("SPECTATING".equals(kind))
		{
			String cab = kv.containsKey("cab") ? kv.get("cab") : "1";
			emitQueueClientState("observing", sid);
			emitStatusText("Spectating live match (P" + cab + " view — Left/Right to switch)");
			String meta = lastSpectateMetaPayload;
			if(meta != null && !meta.isEmpty()) sendQueueControlCmd("SPECTATE_META " + meta);
		}
		else if("SPECTATE_POV".equals(kind))
		{
			String slot = kv.containsKey("slot") ? kv.get("slot") : "1";
			emitStatusText("Spectating live match (P" + slot + " view — Left/Right to switch)");
		}
		else if("SNAP_READY".equals(kind))
		{
			int pIdx = ev.indexOf(" path=");
			String localPath = pIdx >= 0 ? ev.substring(pIdx + 6).trim() : "";
			if(!localPath.isEmpty())
			{
				uploadQueueSnapshotAsync(localPath, kv);
			}
		}
		else if("MATCH_END".equals(kind))
		{
			String res = kv.get("result");
			if("WIN".equals(res) || "LOSS".equals(res))
			{
				emitQueueMatchResult(res, sid);
			}
		}
		else if("REPLAY_SAVED".equals(kind))
		{
			emitUi("replays_updated", new JSONObject());
		}
		else if("STANDBY_RELOAD_NEEDED".equals(kind) || "ACTIVATE_RELOAD_NEEDED".equals(kind))
		{
			JSONObject last = lastQueueAssign;
			if(last != null)
			{
				queueCtrlPeer = null;
				handleQueueAssign(last);
			}
		}
	}

	private static String encodeMetaField(String text)
	{
		if(text == null) return "";
		String s = text.replace('\r', ' ').replace('\n', ' ').trim();
		return s.replace("%", "%25").replace("|", "%7C");
	}

	private String buildSpectateMetaPayload()
	{
		String roomId = currentRoomId;
		if(roomId == null || roomId.isEmpty()) return "";
		JSONObject room = findRoomById(roomId);
		if(room == null || !"queue".equals(room.optString("roomType", ""))) return "";

		int activeSeats = room.optInt("activeSeats", 4) == 2 ? 2 : 4;
		String[] seatNames = new String[]{"", "", "", ""};
		JSONArray seats = room.optJSONArray("seats");
		if(seats != null)
		{
			for(int i = 0; i < seats.length(); i++)
			{
				JSONObject s = seats.optJSONObject(i);
				if(s == null) continue;
				int slot = s.optInt("slot", 0);
				if(slot >= 1 && slot <= 4 && s.optBoolean("occupied", false))
				{
					seatNames[slot - 1] = s.optString("name", "Player").trim();
				}
			}
		}

		StringBuilder nextUp = new StringBuilder();
		String selfEntry = null;
		JSONArray queue = room.optJSONArray("queue");
		int qLen = queue != null ? queue.length() : 0;
		String myId = selfMemberId;
		for(int i = 0; i < qLen; i++)
		{
			JSONObject q = queue.optJSONObject(i);
			if(q == null) continue;
			int pos = q.optInt("pos", i + 1);
			String name = q.optString("name", "Player").trim();
			String mId = q.optString("memberId", "");
			boolean isSelf = (myId != null && !myId.isEmpty() && myId.equals(mId));
			String label = isSelf ? (name + " (#" + pos + " You)") : name;
			if(i < 3)
			{
				if(nextUp.length() > 0) nextUp.append(", ");
				nextUp.append(label);
			}
			else if(isSelf)
			{
				selfEntry = label;
			}
		}
		if(qLen > 3)
		{
			if(selfEntry != null)
			{
				nextUp.append(", ..., ").append(selfEntry);
			}
			else
			{
				nextUp.append(" +").append(qLen - 3);
			}
		}

		return encodeMetaField(seatNames[0]) + "|" +
				encodeMetaField(seatNames[1]) + "|" +
				encodeMetaField(seatNames[2]) + "|" +
				encodeMetaField(seatNames[3]) + "|" +
				encodeMetaField(nextUp.toString()) + "|" +
				activeSeats;
	}

	private void pushSpectateMeta()
	{
		String payload = buildSpectateMetaPayload();
		lastSpectateMetaPayload = payload;
		sendQueueControlCmd(payload.isEmpty() ? "SPECTATE_META CLEAR" : ("SPECTATE_META " + payload));
	}

	private static boolean isValidSnapPath(String rel)
	{
		return rel != null && rel.matches("^/queue-snap/[0-9a-fA-F]{16}$");
	}

	private static boolean isValidBaseSnapPath(String rel)
	{
		return rel != null && rel.matches("^/queue-snap/[0-9a-fA-F]{16}\\?role=base$");
	}

	private static boolean isValidBaseId(String id)
	{
		return id != null && id.matches("^[0-9a-fA-F]{16}$");
	}

	private String formatSnapArmCmd()
	{
		if(!queueSnapArmed) return "SNAP_ARM 0";
		String bid = queueSnapArmBaseId;
		return isValidBaseId(bid) ? ("SNAP_ARM 1 " + bid.toLowerCase(Locale.US)) : "SNAP_ARM 1";
	}

	private boolean ensureSnapBaseSync(String baseId, String baseRel, String sockId)
	{
		if(!isValidBaseId(baseId) || !isValidBaseSnapPath(baseRel) || sockId == null || sockId.isEmpty() || BuildConfig.LOBBY_SERVER_URL == null)
		{
			return false;
		}
		String normId = baseId.toLowerCase(Locale.US);
		synchronized(queueBaseLock)
		{
			if(normId.equals(queueCachedBaseId)) return true;
			HttpURLConnection conn = null;
			File outFile = new File(getCacheDir(), "gsd_base_" + normId + ".st");
			try
			{
				String baseUrl = BuildConfig.LOBBY_SERVER_URL.replaceAll("/+$", "");
				conn = (HttpURLConnection)new URL(baseUrl + baseRel).openConnection();
				conn.setRequestMethod("GET");
				conn.setConnectTimeout(10000);
				conn.setReadTimeout(30000);
				conn.setRequestProperty("X-Lobby-Token", BuildConfig.LOBBY_SECRET);
				conn.setRequestProperty("X-Socket-Id", sockId);
				if(conn.getResponseCode() != 200) return false;
				long contentLen = conn.getContentLengthLong();
				final long maxSnapBytes = 32L * 1024L * 1024L;
				if(contentLen > maxSnapBytes) return false;
				long total = 0;
				boolean tooLarge = false;
				try(InputStream in = conn.getInputStream(); OutputStream out = new FileOutputStream(outFile))
				{
					byte[] buf = new byte[32768];
					int n;
					while((n = in.read(buf)) > 0)
					{
						total += n;
						if(total > maxSnapBytes)
						{
							tooLarge = true;
							break;
						}
						out.write(buf, 0, n);
					}
				}
				if(tooLarge || total == 0 || (contentLen > 0 && total != contentLen))
				{
					try { outFile.delete(); } catch(Exception ignored) {}
					return false;
				}
				queueCachedBaseId = normId;
				sendQueueControlCmd("SNAP_BASE " + normId + " " + outFile.getAbsolutePath());
				return true;
			}
			catch(Exception ignored)
			{
				try { outFile.delete(); } catch(Exception ignored2) {}
				return false;
			}
			finally
			{
				if(conn != null) conn.disconnect();
			}
		}
	}

	private void uploadQueueSnapshotAsync(String localPath, Map<String, String> kv)
	{
		String rel = queueSnapUploadPath;
		Socket s = socket;
		String sockId = (queueSnapSocketId != null && !queueSnapSocketId.isEmpty()) ? queueSnapSocketId : (s != null ? s.id() : null);
		if(!isValidSnapPath(rel) || sockId == null || sockId.isEmpty() || BuildConfig.LOBBY_SERVER_URL == null) return;
		boolean isDelta = "1".equals(kv.get("delta"));
		String baseId = kv.getOrDefault("baseId", "");
		if(!isDelta && isValidBaseId(baseId))
		{
			synchronized(queueBaseLock)
			{
				queueCachedBaseId = baseId.toLowerCase(Locale.US);
			}
		}

		new Thread(() -> {
			File f = new File(localPath);
			HttpURLConnection conn = null;
			try
			{
				if(!f.isFile()) return;
				String base = BuildConfig.LOBBY_SERVER_URL.replaceAll("/+$", "");
				String qs = "slot=" + kv.getOrDefault("slot", "0")
						+ "&cab=" + kv.getOrDefault("cab", "1")
						+ "&prod=" + kv.getOrDefault("prod", "0")
						+ "&fed0=" + kv.getOrDefault("fed0", "0")
						+ "&fed1=" + kv.getOrDefault("fed1", "0")
						+ "&fed2=" + kv.getOrDefault("fed2", "0")
						+ "&fed3=" + kv.getOrDefault("fed3", "0")
						+ "&delta=" + (isDelta ? "1" : "0")
						+ (isValidBaseId(baseId) ? ("&baseId=" + baseId.toLowerCase(Locale.US)) : "");
				conn = (HttpURLConnection)new URL(base + rel + "?" + qs).openConnection();
				conn.setRequestMethod("PUT");
				conn.setDoOutput(true);
				conn.setConnectTimeout(10000);
				conn.setReadTimeout(30000);
				conn.setRequestProperty("Content-Type", "application/octet-stream");
				conn.setRequestProperty("X-Lobby-Token", BuildConfig.LOBBY_SECRET);
				conn.setRequestProperty("X-Socket-Id", sockId);
				conn.setFixedLengthStreamingMode(f.length());
				try(InputStream in = new FileInputStream(f); OutputStream out = conn.getOutputStream())
				{
					byte[] buf = new byte[32768];
					int n;
					while((n = in.read(buf)) > 0) out.write(buf, 0, n);
				}
				conn.getResponseCode();
			}
			catch(Exception ignored) {}
			finally
			{
				if(conn != null) conn.disconnect();
				try { f.delete(); } catch(Exception ignored) {}
			}
		}, "QueueSnapUpload").start();
	}

	private void downloadAndSpectateAsync(JSONObject data)
	{
		String rel = data.optString("snapPath", "");
		Socket s = socket;
		String srvSid = data.optString("socketId", "");
		String sockId = !srvSid.isEmpty() ? srvSid : (s != null ? s.id() : null);
		if(!isValidSnapPath(rel) || sockId == null || sockId.isEmpty() || BuildConfig.LOBBY_SERVER_URL == null) return;

		boolean isDelta = data.optBoolean("isDelta", false);
		String baseId = data.optString("baseId", "").toLowerCase(Locale.US);
		String baseRel = data.optString("baseSnapPath", "");

		final long maxSnapBytes = 32L * 1024L * 1024L;
		new Thread(() -> {
			Thread baseThread = null;
			final boolean[] baseOk = {true};
			if(isDelta && isValidBaseId(baseId) && !baseId.equals(queueCachedBaseId) && isValidBaseSnapPath(baseRel))
			{
				baseThread = new Thread(() -> baseOk[0] = ensureSnapBaseSync(baseId, baseRel, sockId), "QueueSnapBaseDl");
				baseThread.start();
			}
			HttpURLConnection conn = null;
			try
			{
				String base = BuildConfig.LOBBY_SERVER_URL.replaceAll("/+$", "");
				conn = (HttpURLConnection)new URL(base + rel).openConnection();
				conn.setRequestMethod("GET");
				conn.setConnectTimeout(10000);
				conn.setReadTimeout(30000);
				conn.setRequestProperty("X-Lobby-Token", BuildConfig.LOBBY_SECRET);
				conn.setRequestProperty("X-Socket-Id", sockId);
				if(conn.getResponseCode() != 200) return;
				long contentLen = conn.getContentLengthLong();
				if(contentLen > maxSnapBytes) return;

				File outFile = new File(getCacheDir(), "gsd_spec_snap.st");
				long total = 0;
				boolean tooLarge = false;
				try(InputStream in = conn.getInputStream(); OutputStream out = new FileOutputStream(outFile))
				{
					byte[] buf = new byte[32768];
					int n;
					while((n = in.read(buf)) > 0)
					{
						total += n;
						if(total > maxSnapBytes)
						{
							tooLarge = true;
							break;
						}
						out.write(buf, 0, n);
					}
				}
				if(tooLarge || total == 0 || (contentLen > 0 && total != contentLen))
				{
					try { outFile.delete(); } catch(Exception ignored) {}
					return;
				}
				if(baseThread != null)
				{
					baseThread.join(30000);
					if(!baseOk[0])
					{
						try { outFile.delete(); } catch(Exception ignored) {}
						return;
					}
				}
				if(!isDelta && isValidBaseId(baseId))
				{
					synchronized(queueBaseLock)
					{
						queueCachedBaseId = baseId;
					}
				}
				int shadowSlot = data.optInt("shadowSlot", 0);
				int shadowCab = data.optInt("shadowCab", 0);
				int snapProd = data.optInt("snapProd", 0);
				JSONArray fedArr = data.optJSONArray("snapFed");
				int f0 = (fedArr != null && fedArr.length() > 0) ? fedArr.optInt(0, 0) : 0;
				int f1 = (fedArr != null && fedArr.length() > 1) ? fedArr.optInt(1, 0) : 0;
				int f2 = (fedArr != null && fedArr.length() > 2) ? fedArr.optInt(2, 0) : 0;
				int f3 = (fedArr != null && fedArr.length() > 3) ? fedArr.optInt(3, 0) : 0;
				String cmd = "SPECTATE_LOAD " + shadowSlot + " " + shadowCab + " " + snapProd
						+ " " + f0 + " " + f1 + " " + f2 + " " + f3 + " " + outFile.getAbsolutePath();
				if(!sendQueueControlCmd(cmd))
				{
					pendingSpectateCmd = cmd;
				}
			}
			catch(Exception ignored) {}
			finally
			{
				if(conn != null) conn.disconnect();
			}
		}, "QueueSnapDownload").start();
	}

	private void handleQueueAssign(JSONObject data)
	{
		executor.execute(() -> {
			try
			{
				p2pProber.stop();
				if(data == null) throw new IllegalArgumentException("Malformed queue_assign payload");
				String mode = "standby".equals(data.optString("mode", "active")) ? "standby" : "active";
				int slot = data.optInt("slot", 1);
				String targets = data.optString("targets", "");
				if(!targets.isEmpty()) validateTargets(targets);
				else if(!"standby".equals(mode)) throw new IllegalArgumentException("Invalid targets: empty");

				int roomSize = data.optInt("maxPlayers", 4);
				JSONObject activeRoom = findRoomById(currentRoomId);
				String gameId = data.optString("game", "");
				if(gameId.isEmpty()) gameId = connectedGame != null ? connectedGame : selectedGame;
				if(!LobbyRomUtils.isSupportedGame(gameId)) gameId = LobbyRomUtils.DEFAULT_GAME;

				int damageLevel = data.has("damageLevel") && !data.isNull("damageLevel")
						? data.getInt("damageLevel")
						: (activeRoom != null ? activeRoom.optInt("damageLevel", lastDamageLevel) : lastDamageLevel);
				int timer = data.has("timer") && !data.isNull("timer")
						? data.getInt("timer")
						: (activeRoom != null ? activeRoom.optInt("timer", lastTimer) : lastTimer);
				int lockstepDelay = Math.max(0, Math.min(24, data.optInt("lockstepDelay", 0)));
				int rollbackFrames = (data.has("rollbackFrames") && !data.isNull("rollbackFrames"))
						? Math.max(0, Math.min(8, data.optInt("rollbackFrames", 0)))
						: -1;
				String delaySteps = sanitizeDelaySteps(data.opt("delaySteps"));

				lastQueueAssign = data;
				ensureQueueControlSocket();

				// If EmulatorActivity is already running the same game and connected over localhost UDP, switch live!
				boolean forceRelaunch = data.optBoolean("relaunch", false);
				if(!forceRelaunch && EmulatorActivity.isRunning() && queueCtrlPeer != null && gameId.equals(queueCurrentGame))
				{
					if("active".equals(mode))
					{
						if("active".equals(queueCurrentMode) && queueCurrentSlot == slot) return;
						String tArg = targets.isEmpty() ? "-" : targets;
						String sArg = (delaySteps == null || delaySteps.isEmpty()) ? "-" : delaySteps;
						String cmd = "ACTIVATE " + slot + " " + roomSize + " " + lockstepDelay + " " + rollbackFrames + " " + tArg + " " + sArg;
						if(sendQueueControlCmd(cmd))
						{
							queueCurrentMode = "active";
							queueCurrentSlot = slot;
							emitStatusText("Your turn! Activating Cab " + slot + "...");
							return;
						}
					}
					else
					{
						if("standby".equals(queueCurrentMode)) return;
						if(sendQueueControlCmd("STANDBY"))
						{
							queueCurrentMode = "standby";
							emitStatusText("Rotating to Standby Queue...");
							return;
						}
					}
				}

				List<String> missing = LobbyRomUtils.getMissingRomFiles(gameId);
				if(!missing.isEmpty())
				{
					StringBuilder sb = new StringBuilder("Missing required files for ").append(gameId).append(":\n\n");
					for(String m : missing) sb.append("- ").append(m).append("\n");
					throw new IllegalStateException(sb.toString());
				}
				String expectedHash = data.optString("romHash", "");
				if(expectedHash.isEmpty() && activeRoom != null) expectedHash = activeRoom.optString("romHash", "");
				if(LobbyRomUtils.usesRomHash(gameId) && !expectedHash.isEmpty())
				{
					String actualHash = LobbyRomUtils.computeRomHash(this, gameId);
					if(!expectedHash.equals(actualHash))
					{
						throw new IllegalStateException("ROM mismatch before launch (room uses " + expectedHash + ", yours is " + actualHash + ").");
					}
				}

				LobbyRomUtils.copyPatchedBackupRam(this, slot, roomSize, gameId, damageLevel, timer);
				SettingsManager.setPreferenceString("ps2.arcade.ethernet.target", targets);
				SettingsManager.setPreferenceBoolean("ps2.arcade.ethernet.standby", "standby".equals(mode));
				SettingsManager.setPreferenceInteger("ps2.arcade.lobby.ctrlport", queueCtrlPort);
				SettingsManager.setPreferenceString("ps2.arcade.lobby.ctrltoken", queueCtrlToken);
				SettingsManager.setPreferenceString("ps2.arcade.lobby.names", "");
				SettingsManager.setPreferenceInteger("ps2.arcade.lockstep.delay", lockstepDelay);
				if(rollbackFrames >= 0) SettingsManager.setPreferenceInteger("ps2.arcade.rollback.frames", rollbackFrames);
				if(delaySteps != null) SettingsManager.setPreferenceString("ps2.arcade.lockstep.steps", delaySteps);
				applyReplaySavePrefs(gameId, expectedHash != null && !expectedHash.isEmpty() ? expectedHash : (romHash != null ? romHash : ""));
				SettingsManager.save();
				synchronized(queueCtrlLock)
				{
					lastLaunchedLobbyGame = gameId;
					lastLaunchModifiedBackupRam = true;
				}

				queueCurrentMode = mode;
				queueCurrentSlot = slot;
				queueCurrentGame = gameId;
				synchronized(queueCtrlLock)
				{
					lastLaunchedLobbyGame = gameId;
					lastLaunchModifiedBackupRam = true;
				}
				queueCtrlPeer = null;
				pendingSpectateCmd = null;
				emitQueueClientState("booting", 0);
				emitStatusText("standby".equals(mode)
						? ("Pre-booting " + gameId + " in Standby (Queue)...")
						: ("Launching " + gameId + " as Cab " + slot + " -> " + targets));

				final String arcadeDef = gameId + ".arcadedef";
				runOnUiThread(() -> {
					if(!destroyed)
					{
						VirtualMachineManager.launchGame(LobbyActivity.this, arcadeDef, null);
					}
				});
			}
			catch(Exception e)
			{
				emitQueueClientState("closed", 0);
				showDialog("Queue Launch Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				emitStatusText("Queue launch failed");
			}
		});
	}

	private class AndroidLobbyBridge
	{
		@JavascriptInterface
		public String getInitialState()
		{
			playVersion = safePlayVersion();
			JSONObject obj = new JSONObject();
			try
			{
				SharedPreferences sp = PreferenceManager.getDefaultSharedPreferences(LobbyActivity.this);
				JSONObject savedPrefs = new JSONObject();
				if(sp.contains(PREF_LOBBY_NAME)) savedPrefs.put("name", sp.getString(PREF_LOBBY_NAME, "Player"));
				if(sp.contains(PREF_LOBBY_IP)) savedPrefs.put("ip", sp.getString(PREF_LOBBY_IP, ""));
				if(sp.contains(PREF_LOBBY_GAME)) savedPrefs.put("game", sp.getString(PREF_LOBBY_GAME, LobbyRomUtils.DEFAULT_GAME));
				savedPrefs.put("saveReplays", sp.getBoolean(PREF_LOBBY_SAVE_REPLAYS, DEFAULT_SAVE_REPLAYS));
				int savedMaxReplays = Math.max(1, Math.min(100, sp.getInt(PREF_LOBBY_MAX_REPLAYS, DEFAULT_MAX_REPLAYS)));
				savedPrefs.put("maxReplays", savedMaxReplays);

				boolean serverConfigured = BuildConfig.LOBBY_SERVER_URL != null && !BuildConfig.LOBBY_SERVER_URL.isEmpty()
						&& BuildConfig.LOBBY_SECRET != null && !BuildConfig.LOBBY_SECRET.isEmpty();

				obj.put("appVersion", BuildConfig.LOBBY_CLIENT_VERSION);
				obj.put("playVersion", playVersion);
				obj.put("platform", "android");
				obj.put("supportedGames", new JSONArray(LobbyRomUtils.SUPPORTED_GAMES));
				obj.put("defaultGame", LobbyRomUtils.DEFAULT_GAME);
				obj.put("installedGames", new JSONArray(LobbyRomUtils.getInstalledGames()));
				obj.put("damageLevels", new JSONArray(LobbyRomUtils.DAMAGE_LEVELS));
				obj.put("defaultDamageLevel", LobbyRomUtils.DEFAULT_DAMAGE_LEVEL);
				obj.put("timerOptions", new JSONArray(LobbyRomUtils.TIMER_OPTIONS));
				obj.put("defaultTimer", LobbyRomUtils.DEFAULT_TIMER);
				obj.put("serverConfigured", serverConfigured);
				obj.put("savedPrefs", savedPrefs);
			}
			catch(Exception ignored)
			{
			}
			return obj.toString();
		}

		@JavascriptInterface
		public String getRomHash(String json)
		{
			String gameId = LobbyRomUtils.DEFAULT_GAME;
			try
			{
				JSONObject req = new JSONObject(json);
				gameId = req.optString("game", LobbyRomUtils.DEFAULT_GAME);
			}
			catch(Exception ignored)
			{
			}
			return buildRomInfo(gameId).toString();
		}

		@JavascriptInterface
		public void savePrefs(String json)
		{
			try
			{
				JSONObject p = new JSONObject(json);
				SharedPreferences sp = PreferenceManager.getDefaultSharedPreferences(LobbyActivity.this);
				SharedPreferences.Editor ed = sp.edit();
				if(p.has("name")) ed.putString(PREF_LOBBY_NAME, p.optString("name", "Player"));
				if(p.has("ip")) ed.putString(PREF_LOBBY_IP, p.optString("ip", ""));
				if(p.has("game")) ed.putString(PREF_LOBBY_GAME, p.optString("game", LobbyRomUtils.DEFAULT_GAME));
				if(p.has("saveReplays")) ed.putBoolean(PREF_LOBBY_SAVE_REPLAYS, p.optBoolean("saveReplays", DEFAULT_SAVE_REPLAYS));
				if(p.has("maxReplays")) ed.putInt(PREF_LOBBY_MAX_REPLAYS, Math.max(1, Math.min(100, p.optInt("maxReplays", DEFAULT_MAX_REPLAYS))));
				ed.apply();
			}
			catch(Exception ignored)
			{
			}
		}

		@JavascriptInterface
		public void connect(String json)
		{
			executor.execute(() -> {
				if(socket != null && socket.connected()) return;
				if(BuildConfig.LOBBY_SERVER_URL == null || BuildConfig.LOBBY_SERVER_URL.isEmpty() ||
						BuildConfig.LOBBY_SECRET == null || BuildConfig.LOBBY_SECRET.isEmpty())
				{
					showDialog("Configuration Error", "Lobby server URL or secret is not configured in this APK build.", true);
					return;
				}

				String gameId = LobbyRomUtils.DEFAULT_GAME;
				String ipVal = "";
				try
				{
					JSONObject req = new JSONObject(json);
					gameId = req.optString("game", LobbyRomUtils.DEFAULT_GAME);
					ipVal = req.optString("ip", "").trim();
				}
				catch(Exception ignored)
				{
				}
				if(!LobbyRomUtils.isSupportedGame(gameId)) gameId = LobbyRomUtils.DEFAULT_GAME;
				selectedGame = gameId;
				playVersion = safePlayVersion();

				List<String> missing = LobbyRomUtils.getMissingRomFiles(gameId);
				if(!missing.isEmpty())
				{
					StringBuilder sb = new StringBuilder("The following required files for ")
							.append(gameId)
							.append(" were not found.\nTap \"Add Folder\" to select your arcade ROM folder:\n\n");
					for(String m : missing) sb.append("- ").append(m).append("\n");
					showDialog("Missing Game Files", sb.toString(), false);
					return;
				}

				String computedHash = null;
				if(LobbyRomUtils.usesRomHash(gameId))
				{
					try
					{
						computedHash = LobbyRomUtils.computeRomHash(LobbyActivity.this, gameId);
					}
					catch(Exception e)
					{
						showDialog("Invalid Game Files", e.getMessage() != null ? e.getMessage() : e.toString(), false);
						return;
					}
					romHash = computedHash;
				}
				else
				{
					romHash = null;
				}
				emitUi("rom_info", buildRomInfo(gameId));

				if(!ipVal.isEmpty() && !isValidIpOrIpPort(ipVal))
				{
					showDialog("Invalid IP", "Enter a valid IP or IP:Port, or leave it blank.", false);
					return;
				}

				desiredGame = gameId;
				desiredRomHash = computedHash;
				userWantsConnection = true;
				hasConnectedOnce = false;
				reconnectOnResume = false;
				requestNotificationPermissionIfNeeded();
				openSocket(gameId, computedHash, false);
			});
		}

		@JavascriptInterface
		public void disconnect()
		{
			executor.execute(() -> {
				userWantsConnection = false;
				hasConnectedOnce = false;
				reconnectOnResume = false;
				stopForegroundNotification();
				p2pProber.stop();
				stopQueueControl();
				disconnectSocketInternal();
				currentRoomId = null;
				connectedGame = null;
				p2pSelfSlot = null;
				roomsData = new JSONArray();
				emitDisconnected("Disconnected");
			});
		}

		@JavascriptInterface
		public void joinRoom(String json)
		{
			executor.execute(() -> {
				Socket s = socket;
				if(s == null || !s.connected()) return;
				try
				{
					JSONObject data = new JSONObject(json);
					String gameId = connectedGame != null ? connectedGame : data.optString("game", LobbyRomUtils.DEFAULT_GAME);
					String roomId = data.optString("roomId", "").trim();
					playVersion = safePlayVersion();

					JSONObject existing = findRoomById(roomId);
					if(existing != null)
					{
						String roomPlayVer = existing.optString("playVersion", "");
						String baseRoomVer = roomPlayVer.trim().replaceFirst("(?i)-\\d+-g[0-9a-f]+(?:-dirty)?$", "");
						String baseMyVer = (playVersion != null ? playVersion.trim() : "").replaceFirst("(?i)-\\d+-g[0-9a-f]+(?:-dirty)?$", "");
						if(!roomPlayVer.isEmpty() && !"unknown".equals(roomPlayVer) && !roomPlayVer.endsWith("+")
								&& playVersion != null && !baseRoomVer.equals(baseMyVer))
						{
							showDialog("Play! Version Mismatch",
									"Room \"" + roomId + "\" requires Play! " + roomPlayVer + ", but you have " + playVersion + ".",
									false);
							return;
						}
					}

					int damageLevel = data.optInt("damageLevel", LobbyRomUtils.DEFAULT_DAMAGE_LEVEL);
					int timer = data.optInt("timer", LobbyRomUtils.DEFAULT_TIMER);
					lastDamageLevel = damageLevel;
					lastTimer = timer;

					JSONObject payload = new JSONObject();
					payload.put("roomId", roomId);
					String name = data.optString("name", "Player").trim();
					payload.put("name", name.isEmpty() ? "Player" : name);
					payload.put("ip", data.optString("ip", "").trim());
					payload.put("roomType", "queue".equals(data.optString("roomType", "standard")) ? "queue" : "standard");
					payload.put("activeSeats", data.optInt("activeSeats", 4));
					payload.put("maxPlayers", data.optInt("maxPlayers", 4));
					payload.put("playVersion", playVersion);
					payload.put("useRelay", data.optBoolean("useRelay", true));
					payload.put("game", gameId);
					payload.put("damageLevel", damageLevel);
					payload.put("timer", timer);

					if(LobbyRomUtils.usesRomHash(gameId))
					{
						try
						{
							romHash = LobbyRomUtils.computeRomHash(LobbyActivity.this, gameId);
							emitUi("rom_info", buildRomInfo(gameId));
						}
						catch(Exception e)
						{
							showDialog("Invalid Game Files", e.getMessage() != null ? e.getMessage() : e.toString(), false);
							return;
						}
						payload.put("romHash", romHash);
					}
					else
					{
						romHash = null;
					}

					s.emit("join_room", payload);
				}
				catch(Exception e)
				{
					showDialog("Lobby", e.getMessage() != null ? e.getMessage() : e.toString(), false);
				}
			});
		}

		@JavascriptInterface
		public void leaveRoom()
		{
			executor.execute(() -> {
				Socket s = socket;
				if(s != null && s.connected()) s.emit("leave_room");
			});
		}

		@JavascriptInterface
		public void updateRoomSettings(String json)
		{
			executor.execute(() -> {
				Socket s = socket;
				if(s == null || !s.connected() || currentRoomId == null) return;
				try
				{
					JSONObject data = new JSONObject(json);
					int maxPlayers = data.optInt("maxPlayers", 4);
					int damageLevel = data.optInt("damageLevel", LobbyRomUtils.DEFAULT_DAMAGE_LEVEL);
					int timer = data.optInt("timer", LobbyRomUtils.DEFAULT_TIMER);
					lastDamageLevel = damageLevel;
					lastTimer = timer;

					JSONObject payload = new JSONObject();
					payload.put("activeSeats", data.optInt("activeSeats", 4));
					payload.put("maxPlayers", maxPlayers);
					payload.put("damageLevel", damageLevel);
					payload.put("timer", timer);
					s.emit("update_room_settings", payload);
				}
				catch(Exception ignored)
				{
				}
			});
		}

		@JavascriptInterface
		public void toggleReady()
		{
			executor.execute(() -> {
				Socket s = socket;
				if(s != null && s.connected()) s.emit("toggle_ready");
			});
		}

		@JavascriptInterface
		public void openUrl(String json)
		{
			try
			{
				JSONObject data = new JSONObject(json);
				String url = data.optString("url", "").trim();
				if(url.isEmpty()) return;
				for(int i = 0; i < url.length(); i++)
				{
					char c = url.charAt(i);
					if(Character.isWhitespace(c) || c < 32) return;
				}
				Uri uri = Uri.parse(url);
				if("https".equalsIgnoreCase(uri.getScheme()) && uri.getHost() != null && !uri.getHost().isEmpty())
				{
					runOnUiThread(() -> {
						try
						{
							startActivity(new Intent(Intent.ACTION_VIEW, uri));
						}
						catch(Exception ignored)
						{
						}
					});
				}
			}
			catch(Exception ignored)
			{
			}
		}

		@JavascriptInterface
		public void pickRomFolder()
		{
			runOnUiThread(() -> {
				try
				{
					Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
					intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
					intent.addFlags(Intent.FLAG_GRANT_PREFIX_URI_PERMISSION);
					intent.addFlags(Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
					intent.putExtra(Intent.EXTRA_LOCAL_ONLY, true);
					startActivityForResult(intent, REQUEST_PICK_ROM_FOLDER);
				}
				catch(Exception e)
				{
					showDialog("Error", "Unable to open folder picker: " + e.getMessage(), true);
				}
			});
		}

		@JavascriptInterface
		public void checkForUpdates(String json)
		{
			boolean forceShow = false;
			try
			{
				if(json != null && !json.isEmpty())
				{
					forceShow = new JSONObject(json).optBoolean("forceShow", false);
				}
			}
			catch(Exception ignored)
			{
			}
			checkForUpdatesAsync(forceShow);
		}

		@JavascriptInterface
		public void startUpdate()
		{
			startUpdateAsync();
		}

		@JavascriptInterface
		public String getTexturePackStatus()
		{
			return buildTexturePackStatusJson().toString();
		}

		@JavascriptInterface
		public String setHdTexturesEnabled(String json)
		{
			JSONObject res = new JSONObject();
			try
			{
				boolean enabled = false;
				if(json != null && !json.isEmpty())
				{
					enabled = new JSONObject(json).optBoolean("enabled", false);
				}
				SettingsManager.setPreferenceBoolean("renderer.hdtextures", enabled);
				SettingsManager.save();
				res.put("ok", true);
				res.put("enabled", enabled);
			}
			catch(Exception e)
			{
				try
				{
					res.put("ok", false);
					res.put("enabled", SettingsManager.getPreferenceBoolean("renderer.hdtextures"));
				}
				catch(Exception ignored)
				{
				}
			}
			return res.toString();
		}

		@JavascriptInterface
		public String removeTexturePack()
		{
			JSONObject res = new JSONObject();
			synchronized(texPackLock)
			{
				if(texPackBusy)
				{
					try { res.put("ok", false); } catch(Exception ignored) {}
					return res.toString();
				}
			}
			try
			{
				File dir = getTexturesReplacementsDir();
				if(dir.exists()) deleteRecursive(dir);
				SettingsManager.setPreferenceBoolean("renderer.hdtextures", false);
				SettingsManager.save();
				emitStatusText("HD Texture Pack removed.");
				res.put("ok", true);
			}
			catch(Exception e)
			{
				showDialog("Uninstall Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				try { res.put("ok", false); } catch(Exception ignored) {}
			}
			return res.toString();
		}

		@JavascriptInterface
		public void checkTexturePackUpdate()
		{
			checkTexturePackUpdateAsync();
		}

		@JavascriptInterface
		public void downloadTexturePack()
		{
			downloadTexturePackAsync();
		}

		@JavascriptInterface
		public String listReplays()
		{
			JSONObject res = new JSONObject();
			try
			{
				res.put("ok", true);
				res.put("replays", listReplayFilesJson());
			}
			catch(Exception ignored)
			{
			}
			return res.toString();
		}

		@JavascriptInterface
		public void watchReplay(String json)
		{
			executor.execute(() -> {
				try
				{
					JSONObject req = (json != null && !json.isEmpty()) ? new JSONObject(json) : new JSONObject();
					String fileName = req.optString("fileName", "").trim();
					File replayFile = resolveReplayFile(fileName);
					JSONObject meta = readReplayMetadata(replayFile);
					if(meta == null)
					{
						throw new IllegalStateException("Replay file is corrupted or unsupported.");
					}
					String gameId = meta.optString("game", LobbyRomUtils.DEFAULT_GAME);
					if(!LobbyRomUtils.isSupportedGame(gameId))
					{
						throw new IllegalArgumentException("Unsupported game: " + gameId);
					}
					List<String> missing = LobbyRomUtils.getMissingRomFiles(gameId);
					if(!missing.isEmpty())
					{
						StringBuilder sb = new StringBuilder("Missing required files for ").append(gameId).append(":\n\n");
						for(String m : missing) sb.append("- ").append(m).append("\n");
						throw new IllegalStateException(sb.toString());
					}
					String expectedHash = meta.optString("romHash", "").trim();
					if(LobbyRomUtils.usesRomHash(gameId) && !expectedHash.isEmpty())
					{
						String actualHash = LobbyRomUtils.computeRomHash(LobbyActivity.this, gameId);
						if(!expectedHash.equals(actualHash))
						{
							throw new IllegalStateException(
									"ROM mismatch for this replay (recorded with " + expectedHash + ", yours is " + actualHash + ")."
							);
						}
					}

					SettingsManager.setPreferenceString("ps2.arcade.ethernet.target", "");
					SettingsManager.setPreferenceBoolean("ps2.arcade.ethernet.standby", true);
					SettingsManager.setPreferenceInteger("ps2.arcade.lobby.ctrlport", 0);
					SettingsManager.setPreferenceString("ps2.arcade.lobby.ctrltoken", "");
					SettingsManager.setPreferenceString("ps2.arcade.lobby.names", "");
					SettingsManager.setPreferenceInteger("ps2.arcade.lockstep.delay", 0);
					SettingsManager.setPreferenceInteger("ps2.arcade.rollback.frames", 0);
					SettingsManager.setPreferenceBoolean("ps2.arcade.replay.save", false);
					SettingsManager.setPreferenceString("ps2.arcade.replay.game", gameId);
					SettingsManager.setPreferenceString("ps2.arcade.replay.romhash", expectedHash);
					SettingsManager.setPreferenceString("ps2.arcade.replay.playpath", replayFile.getCanonicalPath());
					SettingsManager.save();
					synchronized(queueCtrlLock)
					{
						lastLaunchedLobbyGame = gameId;
						lastLaunchModifiedBackupRam = false;
					}

					emitStatusText("Playing replay (" + gameId + ")...");
					final String arcadeDef = gameId + ".arcadedef";
					runOnUiThread(() -> {
						if(!destroyed)
						{
							VirtualMachineManager.launchGame(LobbyActivity.this, arcadeDef, null);
						}
					});
				}
				catch(Exception e)
				{
					showDialog("Replay Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				}
			});
		}

		@JavascriptInterface
		public String deleteReplay(String json)
		{
			JSONObject res = new JSONObject();
			try
			{
				JSONObject req = (json != null && !json.isEmpty()) ? new JSONObject(json) : new JSONObject();
				String fileName = req.optString("fileName", "").trim();
				File replayFile = resolveReplayFile(fileName);
				boolean ok = replayFile.delete();
				res.put("ok", ok);
				res.put("replays", listReplayFilesJson());
			}
			catch(Exception e)
			{
				showDialog("Delete Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				try
				{
					res.put("ok", false);
					res.put("replays", listReplayFilesJson());
				}
				catch(Exception ignored)
				{
				}
			}
			return res.toString();
		}

		@JavascriptInterface
		public String togglePinReplay(String json)
		{
			JSONObject res = new JSONObject();
			try
			{
				JSONObject req = (json != null && !json.isEmpty()) ? new JSONObject(json) : new JSONObject();
				String fileName = req.optString("fileName", "").trim();
				File src = resolveReplayFile(fileName);
				File dir = src.getParentFile();
				String base = src.getName();
				String targetName = base.startsWith("saved_") ? base.substring(6) : ("saved_" + base);
				if(!targetName.endsWith(".gsdrep") || targetName.length() <= 7)
				{
					throw new IllegalArgumentException("Invalid target filename.");
				}
				File dst = new File(dir, targetName);
				if(dst.exists() && !dst.equals(src))
				{
					String stem = targetName.substring(0, targetName.length() - 7);
					for(int i = 1; i < 100 && dst.exists(); i++)
					{
						dst = new File(dir, stem + "_" + i + ".gsdrep");
					}
				}
				boolean ok = src.renameTo(dst);
				res.put("ok", ok);
				res.put("replays", listReplayFilesJson());
			}
			catch(Exception e)
			{
				showDialog("Pin Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				try
				{
					res.put("ok", false);
					res.put("replays", listReplayFilesJson());
				}
				catch(Exception ignored)
				{
				}
			}
			return res.toString();
		}

		@JavascriptInterface
		public void shareReplay(String json)
		{
			executor.execute(() -> {
				try
				{
					JSONObject req = (json != null && !json.isEmpty()) ? new JSONObject(json) : new JSONObject();
					String fileName = req.optString("fileName", "").trim();
					File replayFile = resolveReplayFile(fileName);
					Uri uri = FileProvider.getUriForFile(LobbyActivity.this, BuildConfig.APPLICATION_ID + ".fileprovider", replayFile);
					runOnUiThread(() -> {
						if(destroyed) return;
						try
						{
							Intent share = new Intent(Intent.ACTION_SEND);
							share.setType("application/octet-stream");
							share.putExtra(Intent.EXTRA_STREAM, uri);
							share.putExtra(Intent.EXTRA_SUBJECT, replayFile.getName());
							share.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
							startActivity(Intent.createChooser(share, "Share replay"));
						}
						catch(Exception e)
						{
							showDialog("Share Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
						}
					});
				}
				catch(Exception e)
				{
					showDialog("Share Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
				}
			});
		}

		@JavascriptInterface
		public void importReplay()
		{
			runOnUiThread(() -> {
				if(destroyed) return;
				try
				{
					Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
					intent.addCategory(Intent.CATEGORY_OPENABLE);
					intent.setType("*/*");
					startActivityForResult(intent, REQUEST_IMPORT_REPLAY);
				}
				catch(Exception e)
				{
					showDialog("Import Failed", "Unable to open file picker: " + e.getMessage(), true);
				}
			});
		}
	}

	private void importReplayFromUriAsync(Uri fileUri)
	{
		executor.execute(() -> {
			File tmpFile = null;
			try
			{
				File dir = getReplaysDir();
				if(!dir.exists()) dir.mkdirs();

				String srcName = "replay.gsdrep";
				DocumentFile doc = DocumentFile.fromSingleUri(LobbyActivity.this, fileUri);
				if(doc != null && doc.getName() != null && !doc.getName().trim().isEmpty())
				{
					srcName = doc.getName().trim();
				}
				if(srcName.endsWith(".gsdrep"))
				{
					srcName = srcName.substring(0, srcName.length() - 7);
				}
				StringBuilder cleanStem = new StringBuilder();
				for(int i = 0; i < srcName.length() && cleanStem.length() < 64; i++)
				{
					char c = srcName.charAt(i);
					if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
					{
						cleanStem.append(c);
					}
				}
				String stem = cleanStem.length() > 0 ? cleanStem.toString() : "replay";
				if(stem.startsWith("imp_")) stem = stem.substring(4);
				if(!stem.startsWith("saved_")) stem = "saved_" + stem;

				File dst = new File(dir, stem + ".gsdrep");
				for(int i = 1; i < 100 && dst.exists(); i++)
				{
					dst = new File(dir, stem + "_" + i + ".gsdrep");
				}
				tmpFile = new File(dir, dst.getName() + ".tmp");

				long total = 0;
				try(InputStream in = getContentResolver().openInputStream(fileUri);
				    OutputStream out = new FileOutputStream(tmpFile))
				{
					if(in == null) throw new IllegalStateException("Unable to open selected file.");
					byte[] buf = new byte[65536];
					int n;
					while((n = in.read(buf)) > 0)
					{
						total += n;
						if(total > REPLAY_MAX_IMPORT_BYTES)
						{
							throw new IllegalStateException("File exceeds maximum replay size (64 MB).");
						}
						out.write(buf, 0, n);
					}
				}

				JSONObject meta = validateReplayFile(tmpFile);
				if(meta == null)
				{
					throw new IllegalArgumentException("Selected file is not a valid or supported GSD replay (.gsdrep).");
				}
				if(!tmpFile.renameTo(dst))
				{
					throw new IllegalStateException("Failed to save imported replay.");
				}
				tmpFile = null;
				emitStatusText("Imported replay: " + dst.getName());
				emitUi("replays_updated", new JSONObject());
			}
			catch(Exception e)
			{
				if(tmpFile != null && tmpFile.exists()) tmpFile.delete();
				showDialog("Import Failed", e.getMessage() != null ? e.getMessage() : e.toString(), true);
			}
		});
	}

	private void applyReplaySavePrefs(String gameId, String hash)
	{
		SharedPreferences sp = PreferenceManager.getDefaultSharedPreferences(this);
		boolean saveReplays = sp.getBoolean(PREF_LOBBY_SAVE_REPLAYS, DEFAULT_SAVE_REPLAYS);
		int maxReplays = Math.max(1, Math.min(100, sp.getInt(PREF_LOBBY_MAX_REPLAYS, DEFAULT_MAX_REPLAYS)));
		SettingsManager.setPreferenceBoolean("ps2.arcade.replay.save", saveReplays);
		SettingsManager.setPreferenceInteger("ps2.arcade.replay.max", maxReplays);
		SettingsManager.setPreferenceString("ps2.arcade.replay.game", gameId != null ? gameId : "");
		SettingsManager.setPreferenceString("ps2.arcade.replay.romhash", hash != null ? hash : "");
		SettingsManager.setPreferenceString("ps2.arcade.replay.playpath", "");
	}

	private File getReplaysDir()
	{
		String base = NativeInterop.getBaseDataPath();
		return new File(base, "replays");
	}

	private File getTexturesReplacementsDir()
	{
		String base = NativeInterop.getBaseDataPath();
		return new File(new File(base, "textures"), "replacements");
	}

	private static void deleteRecursive(File target)
	{
		if(target == null || !target.exists()) return;
		if(target.isDirectory())
		{
			File[] children = target.listFiles();
			if(children != null)
			{
				for(File c : children) deleteRecursive(c);
			}
		}
		target.delete();
	}

	private static void countTextureFiles(File dir, long[] stats)
	{
		File[] children = dir.listFiles();
		if(children == null) return;
		for(File f : children)
		{
			if(f.isDirectory())
			{
				countTextureFiles(f, stats);
			}
			else if(f.isFile())
			{
				String low = f.getName().toLowerCase(java.util.Locale.US);
				if(low.endsWith(".png") || low.endsWith(".jpg") || low.endsWith(".jpeg"))
				{
					stats[0]++;
					stats[1] += f.length();
				}
			}
		}
	}

	private JSONObject buildTexturePackStatusJson()
	{
		JSONObject obj = new JSONObject();
		try
		{
			File dir = getTexturesReplacementsDir();
			String installedVer = "";
			long[] stats = new long[]{0L, 0L};
			if(dir.isDirectory())
			{
				File metaFile = new File(dir, "pack_info.json");
				if(metaFile.isFile() && metaFile.length() < 65536L)
				{
					try(FileInputStream fis = new FileInputStream(metaFile))
					{
						byte[] raw = new byte[(int)metaFile.length()];
						int read = 0;
						while(read < raw.length)
						{
							int n = fis.read(raw, read, raw.length - read);
							if(n <= 0) break;
							read += n;
						}
						JSONObject meta = new JSONObject(new String(raw, 0, read, StandardCharsets.UTF_8));
						installedVer = meta.optString("version", "").trim();
					}
					catch(Exception ignored)
					{
					}
				}
				countTextureFiles(dir, stats);
			}
			obj.put("ok", true);
			obj.put("installedVersion", installedVer);
			obj.put("fileCount", stats[0]);
			obj.put("totalBytes", stats[1]);
			obj.put("enabled", SettingsManager.getPreferenceBoolean("renderer.hdtextures"));
			synchronized(texPackLock)
			{
				obj.put("busy", texPackBusy);
				obj.put("latest", latestTexPack != null ? latestTexPack : JSONObject.NULL);
			}
		}
		catch(Exception ignored)
		{
		}
		return obj;
	}

	private static boolean isAllowedHdPackUrl(String url)
	{
		if(url == null || url.isEmpty()) return false;
		for(int i = 0; i < url.length(); i++)
		{
			char c = url.charAt(i);
			if(Character.isWhitespace(c) || c < 32) return false;
		}
		try
		{
			URL parsed = new URL(url);
			if(!"https".equalsIgnoreCase(parsed.getProtocol())) return false;
			if(parsed.getUserInfo() != null) return false;
			int port = parsed.getPort();
			if(port != -1 && port != 443) return false;
			String host = parsed.getHost();
			if(host == null || host.isEmpty()) return false;
			String lower = host.toLowerCase(java.util.Locale.US);
			if("github.com".equals(lower))
			{
				return url.startsWith(HD_PACK_RELEASE_DOWNLOAD_PREFIX);
			}
			return "objects.githubusercontent.com".equals(lower)
					|| "release-assets.githubusercontent.com".equals(lower);
		}
		catch(Exception e)
		{
			return false;
		}
	}

	private JSONObject fetchLatestHdPackReleaseSync() throws Exception
	{
		HttpURLConnection conn = null;
		try
		{
			conn = (HttpURLConnection)new URL(HD_PACK_LATEST_RELEASE_API).openConnection();
			conn.setRequestMethod("GET");
			conn.setConnectTimeout(10000);
			conn.setReadTimeout(10000);
			conn.setRequestProperty("Accept", "application/vnd.github+json");
			conn.setRequestProperty("User-Agent", "GSDLobby-Android/" + BuildConfig.LOBBY_CLIENT_VERSION);
			int code = conn.getResponseCode();
			if(code == 404) return null;
			if(code != 200) throw new RuntimeException("GitHub API HTTP " + code);

			ByteArrayOutputStream baos = new ByteArrayOutputStream();
			byte[] buf = new byte[8192];
			int n;
			int totalRead = 0;
			try(InputStream in = conn.getInputStream())
			{
				while((n = in.read(buf)) > 0)
				{
					totalRead += n;
					if(totalRead > 2 * 1024 * 1024) return null;
					baos.write(buf, 0, n);
				}
			}
			JSONObject rel = new JSONObject(baos.toString("UTF-8"));
			if(rel.optBoolean("draft", false) || rel.optBoolean("prerelease", false)) return null;

			String tag = rel.optString("tag_name", "").trim();
			String latestVer = (tag.startsWith("v") || tag.startsWith("V")) ? tag.substring(1) : tag;
			if(parseSemver(latestVer) == null) return null;

			JSONArray assets = rel.optJSONArray("assets");
			if(assets == null) return null;
			JSONObject zipAsset = null;
			for(int i = 0; i < assets.length(); i++)
			{
				JSONObject a = assets.optJSONObject(i);
				if(a != null && a.optString("name", "").toLowerCase(java.util.Locale.US).endsWith(".zip"))
				{
					zipAsset = a;
					break;
				}
			}
			if(zipAsset == null) return null;
			String dlUrl = zipAsset.optString("browser_download_url", "").trim();
			if(!dlUrl.startsWith(HD_PACK_RELEASE_DOWNLOAD_PREFIX)) return null;
			String sha256Hex = parseSha256Digest(zipAsset.optString("digest", ""));

			JSONObject info = new JSONObject();
			info.put("version", latestVer);
			info.put("tag", tag);
			info.put("notes", rel.optString("body", "").trim());
			info.put("url", dlUrl);
			info.put("size", zipAsset.optLong("size", 0L));
			info.put("sha256", sha256Hex);
			return info;
		}
		finally
		{
			if(conn != null) conn.disconnect();
		}
	}

	private void emitTexturePackStatus(String status, int percent, String message, JSONObject latest, String error)
	{
		try
		{
			JSONObject payload = new JSONObject();
			payload.put("status", status);
			if(percent >= 0) payload.put("percent", percent);
			if(message != null) payload.put("message", message);
			if(latest != null) payload.put("latest", latest);
			if(error != null) payload.put("error", error);
			emitUi("texture_pack", payload);
		}
		catch(Exception ignored)
		{
		}
	}

	private void checkTexturePackUpdateAsync()
	{
		updateExecutor.execute(() -> {
			if(destroyed) return;
			try
			{
				JSONObject info = fetchLatestHdPackReleaseSync();
				synchronized(texPackLock)
				{
					latestTexPack = info;
				}
				emitTexturePackStatus("checked", -1, null, info, null);
			}
			catch(Exception e)
			{
				emitTexturePackStatus("checked", -1, null, null, "Check failed: " + (e.getMessage() != null ? e.getMessage() : e.toString()));
			}
		});
	}

	private static int safeExtractTextureZip(File zipFile, File destDir) throws Exception
	{
		if(!destDir.exists() && !destDir.mkdirs())
		{
			throw new IllegalStateException("Failed to create texture staging folder.");
		}
		String destCanon = destDir.getCanonicalPath() + File.separator;
		int extracted = 0;
		long totalWritten = 0L;
		byte[] buf = new byte[65536];
		try(ZipInputStream zis = new ZipInputStream(new FileInputStream(zipFile)))
		{
			ZipEntry entry;
			while((entry = zis.getNextEntry()) != null)
			{
				String name = entry.getName();
				if(name == null || name.isEmpty() || name.startsWith("/") || name.startsWith("\\")
						|| name.contains("..") || name.contains(":"))
				{
					throw new IllegalArgumentException("Unsafe zip entry path: " + name);
				}
				if(entry.isDirectory()) continue;
				String lower = name.toLowerCase(java.util.Locale.US);
				boolean isMeta = lower.equals("pack_info.json");
				boolean isTex = lower.endsWith(".png") || lower.endsWith(".jpg") || lower.endsWith(".jpeg");
				if(!isMeta && !isTex) continue;
				if(isTex && extracted >= HD_PACK_MAX_FILES)
				{
					throw new IllegalArgumentException("HD Texture Pack exceeds maximum allowed file count.");
				}

				File outFile = new File(destDir, name).getCanonicalFile();
				if(!outFile.getPath().startsWith(destCanon))
				{
					throw new IllegalArgumentException("Zip path traversal detected: " + name);
				}
				File parent = outFile.getParentFile();
				if(parent != null && !parent.exists()) parent.mkdirs();
				try(FileOutputStream fos = new FileOutputStream(outFile))
				{
					int n;
					while((n = zis.read(buf)) > 0)
					{
						totalWritten += n;
						if(totalWritten > HD_PACK_MAX_EXTRACTED_BYTES)
						{
							throw new IllegalArgumentException("HD Texture Pack decompressed size exceeds maximum allowed limit.");
						}
						fos.write(buf, 0, n);
					}
				}
				if(isTex) extracted++;
			}
		}
		return extracted;
	}

	private void downloadTexturePackAsync()
	{
		final JSONObject cachedInfo;
		synchronized(texPackLock)
		{
			if(texPackBusy) return;
			cachedInfo = latestTexPack;
			texPackBusy = true;
		}
		updateExecutor.execute(() -> {
			HttpURLConnection conn = null;
			File workDir = new File(getCacheDir(), "hdpack_" + System.currentTimeMillis());
			File zipFile = new File(workDir, "hd_pack.zip");
			File stageDir = new File(workDir, "stage");
			try
			{
				workDir.mkdirs();
				JSONObject info = (cachedInfo != null) ? cachedInfo : fetchLatestHdPackReleaseSync();
				if(info == null)
				{
					throw new IllegalStateException("No HD Texture Pack release found on GitHub yet.");
				}
				synchronized(texPackLock)
				{
					latestTexPack = info;
				}
				String ver = info.optString("version", "latest");
				String dlUrl = info.optString("url", "");
				long expectedSize = info.optLong("size", 0L);
				String expectedSha256 = info.optString("sha256", "");

				emitTexturePackStatus("downloading", 0, "Downloading v" + ver + "...", null, null);
				String curUrl = dlUrl;
				int code = 0;
				for(int hop = 0; hop < 6; hop++)
				{
					if(!isAllowedHdPackUrl(curUrl))
					{
						throw new RuntimeException("Blocked untrusted HD pack download URL.");
					}
					if(conn != null) conn.disconnect();
					conn = (HttpURLConnection)new URL(curUrl).openConnection();
					conn.setInstanceFollowRedirects(false);
					conn.setConnectTimeout(15000);
					conn.setReadTimeout(30000);
					conn.setRequestProperty("User-Agent", "GSDLobby-Android/" + BuildConfig.LOBBY_CLIENT_VERSION);
					code = conn.getResponseCode();
					if(code == 301 || code == 302 || code == 303 || code == 307 || code == 308)
					{
						String loc = conn.getHeaderField("Location");
						if(loc == null || loc.trim().isEmpty()) throw new RuntimeException("Invalid redirect during download.");
						curUrl = new URL(new URL(curUrl), loc.trim()).toString();
						continue;
					}
					break;
				}
				if(code != 200) throw new RuntimeException("Download failed (HTTP " + code + ")");

				long contentLen = conn.getContentLengthLong();
				long total = (contentLen > 0) ? contentLen : expectedSize;
				if(total > HD_PACK_MAX_BYTES) throw new RuntimeException("HD Texture Pack exceeds maximum allowed size.");

				long downloaded = 0;
				long lastEmitMs = 0;
				byte[] buf = new byte[65536];
				MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
				try(InputStream in = conn.getInputStream(); FileOutputStream fos = new FileOutputStream(zipFile))
				{
					int n;
					while((n = in.read(buf)) > 0)
					{
						downloaded += n;
						if(downloaded > HD_PACK_MAX_BYTES) throw new RuntimeException("HD Texture Pack download exceeded size limit.");
						sha256.update(buf, 0, n);
						fos.write(buf, 0, n);
						long now = System.currentTimeMillis();
						if(now - lastEmitMs >= 150 || (total > 0 && downloaded >= total))
						{
							lastEmitMs = now;
							int pct = (total > 0) ? (int)(downloaded * 100L / total) : 0;
							String msg = (total > 0)
									? String.format(java.util.Locale.US, "Downloading v%s... %d%% (%.1f / %.1f MB)",
									ver, pct, downloaded / (1024.0 * 1024.0), total / (1024.0 * 1024.0))
									: String.format(java.util.Locale.US, "Downloading v%s... (%.1f MB)",
									ver, downloaded / (1024.0 * 1024.0));
							emitTexturePackStatus("downloading", pct, msg, null, null);
						}
					}
				}

				if(expectedSha256 == null || expectedSha256.isEmpty())
				{
					throw new RuntimeException("HD Texture Pack release is missing a SHA-256 integrity digest.");
				}
				String actual = bytesToHex(sha256.digest());
				if(!MessageDigest.isEqual(actual.getBytes(StandardCharsets.US_ASCII), expectedSha256.getBytes(StandardCharsets.US_ASCII)))
				{
					throw new RuntimeException("Downloaded HD Texture Pack failed SHA-256 verification.");
				}

				emitTexturePackStatus("installing", 100, "Extracting v" + ver + "...", null, null);
				int count = safeExtractTextureZip(zipFile, stageDir);
				if(count <= 0) throw new RuntimeException("Archive contained no texture files.");

				File metaFile = new File(stageDir, "pack_info.json");
				if(!metaFile.isFile())
				{
					JSONObject meta = new JSONObject();
					meta.put("version", ver);
					meta.put("fileCount", count);
					try(FileOutputStream fos = new FileOutputStream(metaFile))
					{
						fos.write(meta.toString(2).getBytes(StandardCharsets.UTF_8));
					}
				}

				File targetDir = getTexturesReplacementsDir();
				File targetParent = targetDir.getParentFile();
				if(targetParent != null && !targetParent.exists()) targetParent.mkdirs();
				if(targetDir.exists()) deleteRecursive(targetDir);
				if(!stageDir.renameTo(targetDir))
				{
					// Fallback copy across filesystems (cacheDir -> externalFilesDir)
					org.apache.commons.io.FileUtils.copyDirectory(stageDir, targetDir);
				}

				SettingsManager.setPreferenceBoolean("renderer.hdtextures", true);
				SettingsManager.save();

				synchronized(texPackLock)
				{
					texPackBusy = false;
				}
				emitStatusText("Installed HD Texture Pack v" + ver + " (" + count + " textures).");
				emitTexturePackStatus("installed", 100, "Installed v" + ver + " (" + count + " textures) — HD Textures enabled!", null, null);
			}
			catch(Exception e)
			{
				synchronized(texPackLock)
				{
					texPackBusy = false;
				}
				emitTexturePackStatus("error", -1, "Failed: " + (e.getMessage() != null ? e.getMessage() : e.toString()), null, null);
			}
			finally
			{
				if(conn != null) conn.disconnect();
				deleteRecursive(workDir);
			}
		});
	}

	private File resolveReplayFile(String fileName) throws Exception
	{
		if(fileName == null || fileName.isEmpty() || fileName.contains("/") || fileName.contains("\\")
				|| fileName.contains("..") || !fileName.endsWith(".gsdrep"))
		{
			throw new IllegalArgumentException("Invalid replay filename.");
		}
		File dir = getReplaysDir().getCanonicalFile();
		File f = new File(dir, fileName).getCanonicalFile();
		if(!dir.equals(f.getParentFile()) || !f.isFile())
		{
			throw new java.io.FileNotFoundException("Replay file not found.");
		}
		return f;
	}

	private JSONObject validateReplayFile(File file)
	{
		long sizeBytes = file.length();
		if(sizeBytes < 48L || sizeBytes > REPLAY_MAX_IMPORT_BYTES) return null;
		try(java.io.RandomAccessFile raf = new java.io.RandomAccessFile(file, "r"))
		{
			byte[] hdr = new byte[12];
			raf.readFully(hdr);
			String magic = new String(hdr, 0, 8, StandardCharsets.US_ASCII);
			if(!"GSDREP01".equals(magic)) return null;
			long metaLen = ((hdr[8] & 0xFFL)) | ((hdr[9] & 0xFFL) << 8) | ((hdr[10] & 0xFFL) << 16) | ((hdr[11] & 0xFFL) << 24);
			if(metaLen <= 0L || metaLen > 65536L) return null;
			byte[] metaBytes = new byte[(int)metaLen];
			raf.readFully(metaBytes);
			JSONObject meta = new JSONObject(new String(metaBytes, StandardCharsets.UTF_8));
			if(meta.optInt("version", 0) != 1) return null;
			String gameId = meta.optString("game", "").trim();
			if(!LobbyRomUtils.isSupportedGame(gameId)) return null;

			byte[] u32 = new byte[4];
			raf.readFully(u32);
			long stateLen = ((u32[0] & 0xFFL)) | ((u32[1] & 0xFFL) << 8) | ((u32[2] & 0xFFL) << 16) | ((u32[3] & 0xFFL) << 24);
			if(stateLen < 22L || stateLen > REPLAY_MAX_IMPORT_BYTES) return null;
			byte[] zipMagic = new byte[4];
			raf.readFully(zipMagic);
			if(zipMagic[0] != 0x50 || zipMagic[1] != 0x4B || zipMagic[2] != 0x03 || zipMagic[3] != 0x04) return null;

			long inputsHdrPos = 12L + metaLen + 4L + stateLen;
			if(inputsHdrPos + 8L > sizeBytes) return null;
			raf.seek(inputsHdrPos);
			byte[] inHdr = new byte[8];
			raf.readFully(inHdr);
			long rawInputsLen = ((inHdr[0] & 0xFFL)) | ((inHdr[1] & 0xFFL) << 8) | ((inHdr[2] & 0xFFL) << 16) | ((inHdr[3] & 0xFFL) << 24);
			long compInputsLen = ((inHdr[4] & 0xFFL)) | ((inHdr[5] & 0xFFL) << 8) | ((inHdr[6] & 0xFFL) << 16) | ((inHdr[7] & 0xFFL) << 24);
			if(rawInputsLen < 16L || rawInputsLen > 32L * 1024L * 1024L) return null;
			if(compInputsLen < 2L || compInputsLen > 16L * 1024L * 1024L) return null;
			if(inputsHdrPos + 8L + compInputsLen != sizeBytes) return null;

			String fn = file.getName();
			meta.put("fileName", fn);
			meta.put("sizeBytes", sizeBytes);
			meta.put("pinned", fn.startsWith("saved_"));
			return meta;
		}
		catch(Exception ignored)
		{
			return null;
		}
	}

	private JSONObject readReplayMetadata(File file)
	{
		try(FileInputStream fis = new FileInputStream(file))
		{
			byte[] hdr = new byte[12];
			int read = 0;
			while(read < 12)
			{
				int n = fis.read(hdr, read, 12 - read);
				if(n <= 0) return null;
				read += n;
			}
			String magic = new String(hdr, 0, 8, StandardCharsets.US_ASCII);
			if(!"GSDREP01".equals(magic)) return null;
			int metaLen = (hdr[8] & 0xFF) | ((hdr[9] & 0xFF) << 8) | ((hdr[10] & 0xFF) << 16) | ((hdr[11] & 0xFF) << 24);
			if(metaLen <= 0 || metaLen > 65536) return null;
			byte[] metaBytes = new byte[metaLen];
			read = 0;
			while(read < metaLen)
			{
				int n = fis.read(metaBytes, read, metaLen - read);
				if(n <= 0) return null;
				read += n;
			}
			JSONObject meta = new JSONObject(new String(metaBytes, StandardCharsets.UTF_8));
			String fn = file.getName();
			meta.put("fileName", fn);
			meta.put("sizeBytes", file.length());
			meta.put("pinned", fn.startsWith("saved_"));
			return meta;
		}
		catch(Exception ignored)
		{
			return null;
		}
	}

	private JSONArray listReplayFilesJson()
	{
		JSONArray arr = new JSONArray();
		File dir = getReplaysDir();
		File[] files = dir.listFiles((d, name) -> name != null && name.endsWith(".gsdrep"));
		if(files == null || files.length == 0) return arr;
		List<JSONObject> items = new java.util.ArrayList<>();
		for(File f : files)
		{
			if(!f.isFile()) continue;
			JSONObject meta = readReplayMetadata(f);
			if(meta != null) items.add(meta);
		}
		java.util.Collections.sort(items, (a, b) -> {
			boolean pa = a.optBoolean("pinned", false);
			boolean pb = b.optBoolean("pinned", false);
			if(pa != pb) return pa ? -1 : 1;
			long ta = a.optLong("createdAt", 0L);
			long tb = b.optLong("createdAt", 0L);
			if(ta != tb) return Long.compare(tb, ta);
			return b.optString("fileName", "").compareTo(a.optString("fileName", ""));
		});
		for(JSONObject item : items) arr.put(item);
		return arr;
	}

	private static int[] parseSemver(String raw)
	{
		if(raw == null) return null;
		String s = raw.trim();
		if(s.startsWith("v") || s.startsWith("V")) s = s.substring(1);
		s = s.replaceFirst("-\\d+-g[0-9a-fA-F]+(?:-dirty)?$", "");
		java.util.regex.Matcher m = Pattern.compile("^(\\d+)\\.(\\d+)\\.(\\d+)(?:-(?:beta|rc|alpha)\\.?(\\d+))?$", Pattern.CASE_INSENSITIVE).matcher(s);
		if(!m.matches()) return null;
		int major = Integer.parseInt(m.group(1));
		int minor = Integer.parseInt(m.group(2));
		int patch = Integer.parseInt(m.group(3));
		if(m.group(4) == null)
		{
			return new int[]{ major, minor, patch, 1, 0 };
		}
		return new int[]{ major, minor, patch, 0, Integer.parseInt(m.group(4)) };
	}

	private static boolean isNewerVersion(String latest, String current)
	{
		int[] a = parseSemver(latest);
		int[] b = parseSemver(current);
		if(a == null || b == null) return false;
		for(int i = 0; i < 5; i++)
		{
			if(a[i] != b[i]) return a[i] > b[i];
		}
		return false;
	}

	private static boolean isAllowedUpdateUrl(String url)
	{
		if(url == null || url.isEmpty()) return false;
		for(int i = 0; i < url.length(); i++)
		{
			char c = url.charAt(i);
			if(Character.isWhitespace(c) || c < 32) return false;
		}
		try
		{
			URL parsed = new URL(url);
			if(!"https".equalsIgnoreCase(parsed.getProtocol())) return false;
			if(parsed.getUserInfo() != null) return false;
			int port = parsed.getPort();
			if(port != -1 && port != 443) return false;
			String host = parsed.getHost();
			if(host == null || host.isEmpty()) return false;
			String lower = host.toLowerCase(java.util.Locale.US);
			if("github.com".equals(lower))
			{
				return url.startsWith(GITHUB_RELEASE_DOWNLOAD_PREFIX);
			}
			return "objects.githubusercontent.com".equals(lower)
					|| "release-assets.githubusercontent.com".equals(lower);
		}
		catch(Exception e)
		{
			return false;
		}
	}

	private static String parseSha256Digest(String raw)
	{
		if(raw == null) return "";
		String s = raw.trim().toLowerCase(java.util.Locale.US);
		if(s.isEmpty()) return "";
		if(!s.matches("^sha256:[0-9a-f]{64}$"))
		{
			throw new IllegalArgumentException("Malformed SHA-256 digest");
		}
		return s.substring(7);
	}

	private static String bytesToHex(byte[] bytes)
	{
		StringBuilder sb = new StringBuilder(bytes.length * 2);
		for(byte b : bytes)
		{
			sb.append(String.format(java.util.Locale.US, "%02x", b & 0xFF));
		}
		return sb.toString();
	}

	private void emitUpdateStatus(String status, int percent, String message, String version, String notes, boolean forceShow)
	{
		try
		{
			JSONObject payload = new JSONObject();
			payload.put("status", status);
			if(percent >= 0) payload.put("percent", percent);
			if(message != null) payload.put("message", message);
			if(version != null) payload.put("version", version);
			if(notes != null) payload.put("notes", notes);
			if(forceShow) payload.put("forceShow", true);
			emitUi("update", payload);
		}
		catch(Exception ignored)
		{
		}
	}

	private void checkForUpdatesAsync(boolean forceShow)
	{
		updateExecutor.execute(() -> {
			if(destroyed) return;
			HttpURLConnection conn = null;
			try
			{
				conn = (HttpURLConnection)new URL(GITHUB_LATEST_RELEASE_API).openConnection();
				conn.setRequestMethod("GET");
				conn.setConnectTimeout(10000);
				conn.setReadTimeout(10000);
				conn.setRequestProperty("Accept", "application/vnd.github+json");
				conn.setRequestProperty("User-Agent", "GSDLobby-Android/" + BuildConfig.LOBBY_CLIENT_VERSION);
				if(conn.getResponseCode() != 200) return;

				ByteArrayOutputStream baos = new ByteArrayOutputStream();
				byte[] buf = new byte[8192];
				int n;
				int totalRead = 0;
				try(InputStream in = conn.getInputStream())
				{
					while((n = in.read(buf)) > 0)
					{
						totalRead += n;
						if(totalRead > 2 * 1024 * 1024) return;
						baos.write(buf, 0, n);
					}
				}
				JSONObject rel = new JSONObject(baos.toString("UTF-8"));
				if(rel.optBoolean("draft", false) || rel.optBoolean("prerelease", false)) return;

				String tag = rel.optString("tag_name", "").trim();
				String latestVer = (tag.startsWith("v") || tag.startsWith("V")) ? tag.substring(1) : tag;
				if(parseSemver(latestVer) == null) return;

				JSONArray assets = rel.optJSONArray("assets");
				if(assets == null) return;
				JSONObject apkAsset = null;
				for(int i = 0; i < assets.length(); i++)
				{
					JSONObject a = assets.optJSONObject(i);
					if(a == null) continue;
					String name = a.optString("name", "").toLowerCase(java.util.Locale.US);
					if(name.endsWith(".apk") && name.contains("android"))
					{
						apkAsset = a;
						break;
					}
				}
				if(apkAsset == null)
				{
					for(int i = 0; i < assets.length(); i++)
					{
						JSONObject a = assets.optJSONObject(i);
						if(a != null && a.optString("name", "").toLowerCase(java.util.Locale.US).endsWith(".apk"))
						{
							apkAsset = a;
							break;
						}
					}
				}
				if(apkAsset == null) return;

				String dlUrl = apkAsset.optString("browser_download_url", "").trim();
				if(!dlUrl.startsWith(GITHUB_RELEASE_DOWNLOAD_PREFIX)) return;
				String sha256Hex = parseSha256Digest(apkAsset.optString("digest", ""));

				boolean needsUpdate = isNewerVersion(latestVer, BuildConfig.LOBBY_CLIENT_VERSION)
						|| isNewerVersion(latestVer, BuildConfig.VERSION_NAME);
				if(needsUpdate)
				{
					JSONObject info = new JSONObject();
					info.put("version", latestVer);
					info.put("notes", rel.optString("body", "").trim());
					info.put("url", dlUrl);
					info.put("size", apkAsset.optLong("size", 0L));
					info.put("sha256", sha256Hex);
					synchronized(updateLock)
					{
						availableUpdate = info;
					}
					emitUpdateStatus("available", -1, null, latestVer, info.optString("notes", ""), forceShow);
				}
				else if(forceShow)
				{
					emitUpdateStatus("up_to_date", -1, null, null, null, false);
				}
			}
			catch(Exception ignored)
			{
			}
			finally
			{
				if(conn != null) conn.disconnect();
			}
		});
	}

	private void startUpdateAsync()
	{
		File cachedApk = pendingInstallApk;
		if(cachedApk != null && cachedApk.isFile() && !updateBusy)
		{
			launchApkInstaller(cachedApk);
			return;
		}
		final JSONObject info;
		synchronized(updateLock)
		{
			if(updateBusy || availableUpdate == null) return;
			info = availableUpdate;
			updateBusy = true;
		}

		updateExecutor.execute(() -> {
			HttpURLConnection conn = null;
			File outFile = null;
			try
			{
				String ver = info.optString("version", "latest");
				String dlUrl = info.optString("url", "");
				long expectedSize = info.optLong("size", 0L);
				String expectedSha256 = info.optString("sha256", "");

				File updatesDir = new File(getCacheDir(), "updates");
				if(!updatesDir.exists()) updatesDir.mkdirs();
				File[] oldFiles = updatesDir.listFiles();
				if(oldFiles != null)
				{
					for(File f : oldFiles)
					{
						if(f.isFile() && f.getName().endsWith(".apk")) f.delete();
					}
				}
				String safeVer = ver.replaceAll("[^0-9A-Za-z._-]", "_");
				outFile = new File(updatesDir, "GSDLobby-v" + safeVer + "-android-arm64.apk");

				emitUpdateStatus("downloading", 0, "Downloading v" + ver + "...", ver, null, false);

				String curUrl = dlUrl;
				int code = 0;
				for(int hop = 0; hop < 6; hop++)
				{
					if(!isAllowedUpdateUrl(curUrl))
					{
						throw new RuntimeException("Blocked untrusted update download URL");
					}
					if(conn != null) conn.disconnect();
					conn = (HttpURLConnection)new URL(curUrl).openConnection();
					conn.setInstanceFollowRedirects(false);
					conn.setConnectTimeout(15000);
					conn.setReadTimeout(30000);
					conn.setRequestProperty("User-Agent", "GSDLobby-Android/" + BuildConfig.LOBBY_CLIENT_VERSION);
					code = conn.getResponseCode();
					if(code == 301 || code == 302 || code == 303 || code == 307 || code == 308)
					{
						String loc = conn.getHeaderField("Location");
						if(loc == null || loc.trim().isEmpty())
						{
							throw new RuntimeException("Invalid redirect during download");
						}
						curUrl = new URL(new URL(curUrl), loc.trim()).toString();
						continue;
					}
					break;
				}
				if(code != 200)
				{
					throw new RuntimeException("Download failed (HTTP " + code + ")");
				}
				long contentLen = conn.getContentLengthLong();
				long total = (contentLen > 0) ? contentLen : expectedSize;
				if(total > UPDATE_MAX_APK_BYTES)
				{
					throw new RuntimeException("APK exceeds maximum allowed size");
				}

				long downloaded = 0;
				long lastEmitMs = 0;
				byte[] buf = new byte[32768];
				boolean headerChecked = false;
				MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
				try(InputStream in = conn.getInputStream(); FileOutputStream fos = new FileOutputStream(outFile))
				{
					int n;
					while((n = in.read(buf)) > 0)
					{
						if(!headerChecked)
						{
							if(n < 4 || buf[0] != 0x50 || buf[1] != 0x4B || buf[2] != 0x03 || buf[3] != 0x04)
							{
								throw new RuntimeException("Downloaded file is not a valid APK");
							}
							headerChecked = true;
						}
						downloaded += n;
						if(downloaded > UPDATE_MAX_APK_BYTES)
						{
							throw new RuntimeException("APK download exceeded size limit");
						}
						sha256.update(buf, 0, n);
						fos.write(buf, 0, n);
						long now = System.currentTimeMillis();
						if(now - lastEmitMs >= 150 || (total > 0 && downloaded >= total))
						{
							lastEmitMs = now;
							int pct = (total > 0) ? (int)(downloaded * 100L / total) : 0;
							String msg = (total > 0)
									? String.format(java.util.Locale.US, "Downloading v%s... %d%% (%.1f / %.1f MB)",
									ver, pct, downloaded / 1048576.0, total / 1048576.0)
									: String.format(java.util.Locale.US, "Downloading v%s... (%.1f MB)",
									ver, downloaded / 1048576.0);
							emitUpdateStatus("downloading", pct, msg, ver, null, false);
						}
					}
				}
				if(downloaded < 1024)
				{
					throw new RuntimeException("Downloaded APK is empty");
				}
				if(expectedSha256 != null && !expectedSha256.isEmpty())
				{
					String actualHex = bytesToHex(sha256.digest());
					if(!MessageDigest.isEqual(
							actualHex.getBytes(StandardCharsets.US_ASCII),
							expectedSha256.getBytes(StandardCharsets.US_ASCII)))
					{
						throw new RuntimeException("Downloaded APK failed SHA-256 verification");
					}
				}

				pendingInstallApk = outFile;
				synchronized(updateLock)
				{
					updateBusy = false;
				}
				launchApkInstaller(outFile);
			}
			catch(Exception e)
			{
				if(outFile != null && outFile.exists()) outFile.delete();
				synchronized(updateLock)
				{
					updateBusy = false;
				}
				String msg = e.getMessage() != null ? e.getMessage() : e.toString();
				emitUpdateStatus("error", -1, "Update failed: " + msg, null, null, false);
			}
			finally
			{
				if(conn != null) conn.disconnect();
			}
		});
	}

	private void launchApkInstaller(File apkFile)
	{
		runOnUiThread(() -> {
			if(destroyed) return;
			try
			{
				Uri apkUri = FileProvider.getUriForFile(this, BuildConfig.APPLICATION_ID + ".fileprovider", apkFile);
				Intent install = new Intent(Intent.ACTION_VIEW);
				install.setDataAndType(apkUri, "application/vnd.android.package-archive");
				install.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
				emitUpdateStatus("ready", 100, "Opening Android installer...", null, null, false);
				startActivity(install);
			}
			catch(Exception e)
			{
				emitUpdateStatus("error", -1, "Failed to launch installer: " + e.getMessage(), null, null, false);
			}
		});
	}

	private void updateForegroundNotification()
	{
		if(destroyed || !userWantsConnection) return;
		String text;
		String roomId = currentRoomId;
		if(roomId != null)
		{
			JSONObject active = findRoomById(roomId);
			if(active != null)
			{
				int count = active.optInt("count", 0);
				int maxPlayers = active.optInt("maxPlayers", 4);
				text = "In room: " + roomId + " (" + count + "/" + maxPlayers + " players)";
			}
			else
			{
				text = "In room: " + roomId;
			}
		}
		else
		{
			String g = connectedGame != null ? connectedGame : desiredGame;
			text = "Connected (" + g + ")";
		}
		if(!text.equals(lastNotificationText))
		{
			lastNotificationText = text;
			LobbyForegroundService.startOrUpdate(LobbyActivity.this, text);
		}
	}

	private void stopForegroundNotification()
	{
		lastNotificationText = null;
		LobbyForegroundService.stop(LobbyActivity.this);
	}

	private void requestNotificationPermissionIfNeeded()
	{
		if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU && !askedNotificationPermission)
		{
			askedNotificationPermission = true;
			if(ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS)
					!= PackageManager.PERMISSION_GRANTED)
			{
				runOnUiThread(() -> {
					if(!destroyed)
					{
						ActivityCompat.requestPermissions(
								LobbyActivity.this,
								new String[]{Manifest.permission.POST_NOTIFICATIONS},
								REQUEST_POST_NOTIFICATIONS
						);
					}
				});
			}
		}
	}

	private void emitConnecting(String gameId, String statusText)
	{
		try
		{
			JSONObject connecting = new JSONObject();
			connecting.put("state", "connecting");
			connecting.put("game", gameId);
			connecting.put("playVersion", playVersion);
			connecting.put("romHash", romHash == null ? JSONObject.NULL : romHash);
			emitUi("connection", connecting);
			if(statusText != null && !statusText.isEmpty())
			{
				JSONObject st = new JSONObject();
				st.put("text", statusText);
				emitUi("status", st);
			}
		}
		catch(Exception ignored)
		{
		}
	}

	private void openSocket(String gameId, String computedHash, boolean isReconnect)
	{
		connectedGame = gameId;
		emitConnecting(gameId, isReconnect ? "Reconnecting..." : "Connecting...");
		disconnectSocketInternal();

		try
		{
			Map<String, String> auth = new HashMap<>();
			auth.put("token", BuildConfig.LOBBY_SECRET);
			auth.put("version", BuildConfig.LOBBY_CLIENT_VERSION);
			auth.put("playVersion", playVersion);
			auth.put("game", gameId);
			if(computedHash != null)
			{
				auth.put("romHash", computedHash);
			}

			IO.Options opts = new IO.Options();
			opts.auth = auth;
			opts.transports = new String[]{"polling", "websocket"};
			opts.reconnection = true;
			opts.reconnectionAttempts = 3;
			opts.reconnectionDelay = 1500;
			opts.reconnectionDelayMax = 5000;
			opts.timeout = 5000;

			Socket s = IO.socket(BuildConfig.LOBBY_SERVER_URL, opts);
			bindSocketEvents(s, gameId);
			socket = s;
			s.connect();
		}
		catch(Exception e)
		{
			userWantsConnection = false;
			connectedGame = null;
			emitDisconnected("Connection failed");
			if(!isReconnect)
			{
				showDialog("Connection Error", e.getMessage() != null ? e.getMessage() : e.toString(), true);
			}
		}
	}

	private void emitDisconnected(String statusText)
	{
		try
		{
			JSONObject obj = new JSONObject();
			obj.put("state", "disconnected");
			obj.put("game", JSONObject.NULL);
			obj.put("playVersion", playVersion);
			obj.put("statusText", statusText);
			emitUi("connection", obj);
		}
		catch(Exception ignored)
		{
		}
	}

	private void bindSocketEvents(Socket s, String gameId)
	{
		s.on(Socket.EVENT_CONNECT, args -> {
			if(s != socket) return;
			hasConnectedOnce = true;
			reconnectOnResume = false;
			connectedGame = gameId;
			updateForegroundNotification();
			try
			{
				JSONObject obj = new JSONObject();
				obj.put("state", "connected");
				obj.put("game", gameId);
				obj.put("playVersion", playVersion);
				obj.put("romHash", romHash == null ? JSONObject.NULL : romHash);
				emitUi("connection", obj);
			}
			catch(Exception ignored)
			{
			}
		});

		s.on(Socket.EVENT_CONNECT_ERROR, args -> {
			if(s != socket) return;
			boolean isServerRejection = (args != null && args.length > 0 && args[0] instanceof JSONObject);
			String msg = "Failed to connect to lobby server.";
			if(args != null && args.length > 0 && args[0] != null)
			{
				if(isServerRejection)
				{
					JSONObject errObj = (JSONObject)args[0];
					msg = errObj.optString("message", errObj.toString());
				}
				else if(args[0] instanceof Throwable)
				{
					Throwable t = (Throwable)args[0];
					msg = t.getMessage() != null ? t.getMessage() : t.toString();
				}
				else
				{
					msg = args[0].toString();
				}
			}

			if(isServerRejection)
			{
				userWantsConnection = false;
				hasConnectedOnce = false;
				reconnectOnResume = false;
				stopForegroundNotification();
				disconnectSocketInternal();
				connectedGame = null;
				emitDisconnected("Connection failed");
				showDialog("Connection Error", msg, true);
				return;
			}

			if(!userWantsConnection) return;

			if(!inForeground)
			{
				// Let Socket.IO retry briefly while foreground service keeps network alive
				emitConnecting(gameId, "Reconnecting...");
				return;
			}

			if(hasConnectedOnce)
			{
				// Let Socket.IO retry silently in foreground (handled by EVENT_RECONNECT_FAILED if all fail)
				emitConnecting(gameId, "Reconnecting...");
				return;
			}

			// Initial manual Connect attempt failed while in foreground
			userWantsConnection = false;
			stopForegroundNotification();
			disconnectSocketInternal();
			connectedGame = null;
			emitDisconnected("Connection failed");
			showDialog("Connection Error", msg, true);
		});

		s.io().on(Manager.EVENT_RECONNECT_FAILED, args -> {
			if(s != socket) return;
			if(!inForeground && userWantsConnection)
			{
				reconnectOnResume = true;
				disconnectSocketInternal();
				connectedGame = null;
				return;
			}
			userWantsConnection = false;
			hasConnectedOnce = false;
			reconnectOnResume = false;
			stopForegroundNotification();
			disconnectSocketInternal();
			connectedGame = null;
			emitDisconnected("Connection lost");
		});

		s.on(Socket.EVENT_DISCONNECT, args -> {
			if(s != socket) return;
			p2pProber.stop();
			p2pSelfSlot = null;
			currentRoomId = null;
			roomsData = new JSONArray();
			pushSpectateMeta();

			if(!userWantsConnection)
			{
				stopForegroundNotification();
				connectedGame = null;
				emitDisconnected("Disconnected");
				return;
			}

			// Unexpected drop; Socket.IO will auto-reconnect while foreground service stays active
			emitConnecting(gameId, "Reconnecting...");
		});

		s.on("server_info", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				JSONObject info = (JSONObject)args[0];
				String serverGame = info.optString("game", "");
				if(LobbyRomUtils.isSupportedGame(serverGame))
				{
					connectedGame = serverGame;
				}
				String mId = info.optString("selfMemberId", "");
				if(!mId.isEmpty()) selfMemberId = mId;
				emitUi("server_info", info);
			}
		});

		s.on("rooms_update", args -> {
			JSONArray arr = (args != null && args.length > 0 && args[0] instanceof JSONArray)
					? (JSONArray)args[0]
					: new JSONArray();
			roomsData = arr;
			if(currentRoomId != null && findRoomById(currentRoomId) == null)
			{
				p2pProber.stop();
				p2pSelfSlot = null;
				currentRoomId = null;
			}
			pushSpectateMeta();
			try
			{
				JSONObject payload = new JSONObject();
				payload.put("rooms", arr);
				emitUi("rooms_update", payload);
			}
			catch(Exception ignored)
			{
			}
			updateForegroundNotification();
		});

		s.on("online_count", args -> {
			if(args != null && args.length > 0 && args[0] instanceof Number)
			{
				int count = ((Number)args[0]).intValue();
				if(count >= 0)
				{
					try
					{
						JSONObject obj = new JSONObject();
						obj.put("onlineCount", count);
						emitUi("status", obj);
					}
					catch(Exception ignored)
					{
					}
				}
			}
		});

		s.on("joined_room", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				JSONObject data = (JSONObject)args[0];
				currentRoomId = data.optString("roomId", null);
				String mId = data.optString("selfMemberId", "");
				if(!mId.isEmpty()) selfMemberId = mId;
				if(data.optBoolean("useRelay", false))
				{
					p2pProber.stop();
					p2pSelfSlot = null;
				}
				else if(data.has("selfSlot") && !data.isNull("selfSlot"))
				{
					p2pSelfSlot = data.optInt("selfSlot");
				}
				if(currentRoomId != null)
				{
					updateForegroundNotification();
				}
				pushSpectateMeta();
				emitUi("joined_room", data);
			}
		});

		s.on("p2p_peers", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				JSONObject data = (JSONObject)args[0];
				String rId = data.optString("roomId", "");
				String selfTarget = data.optString("selfTarget", "");
				JSONArray peers = data.optJSONArray("peers");
				if(rId.isEmpty() || !rId.equals(currentRoomId) || peers == null)
				{
					p2pProber.stop();
					p2pSelfSlot = null;
					return;
				}
				if(data.has("selfSlot") && !data.isNull("selfSlot"))
				{
					p2pSelfSlot = data.optInt("selfSlot");
				}
				p2pProber.startOrUpdate(rId, p2pSelfSlot != null ? p2pSelfSlot : 1, selfTarget, peers);
			}
		});

		s.on("left_room", args -> {
			p2pProber.stop();
			lastSpectateMetaPayload = "";
			sendQueueControlCmd("SPECTATE_META CLEAR");
			stopQueueControl();
			p2pSelfSlot = null;
			currentRoomId = null;
			updateForegroundNotification();
			emitUi("left_room", new JSONObject());
		});

		s.on("error_msg", args -> {
			String msg = (args != null && args.length > 0 && args[0] != null) ? args[0].toString() : "Lobby error";
			showDialog("Lobby", msg, false);
		});

		s.on("rtt_ping", args -> {
			if(args != null && args.length > 0 && args[args.length - 1] instanceof Ack)
			{
				((Ack)args[args.length - 1]).call(true);
			}
		});

		s.on("launch_game", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				handleLaunchGame((JSONObject)args[0]);
			}
		});

		s.on("queue_assign", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				handleQueueAssign((JSONObject)args[0]);
			}
		});

		s.on("queue_snap_arm", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				JSONObject d = (JSONObject)args[0];
				queueSnapArmed = d.optBoolean("armed", false);
				queueSnapUploadPath = d.optString("snapPath", "");
				String sidStr = d.optString("socketId", "");
				if(!sidStr.isEmpty()) queueSnapSocketId = sidStr;
				String baseId = d.optString("baseId", "").toLowerCase(Locale.US);
				String baseRel = d.optString("baseSnapPath", "");
				queueSnapArmBaseId = (queueSnapArmed && isValidBaseId(baseId)) ? baseId : null;
				sendQueueControlCmd(formatSnapArmCmd());
				if(queueSnapArmed && isValidBaseId(baseId) && !baseId.equals(queueCachedBaseId) && isValidBaseSnapPath(baseRel))
				{
					String useSid = (queueSnapSocketId != null && !queueSnapSocketId.isEmpty()) ? queueSnapSocketId : s.id();
					new Thread(() -> ensureSnapBaseSync(baseId, baseRel, useSid), "QueueSnapBasePrefetch").start();
				}
			}
		});

		s.on("queue_spectate_snap", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				downloadAndSpectateAsync((JSONObject)args[0]);
			}
		});

		s.on("peer_left", args -> {
			if(args != null && args.length > 0 && args[0] instanceof JSONObject)
			{
				JSONObject d = (JSONObject)args[0];
				int slot = d.optInt("slot", 0);
				long sid = d.optLong("senderId", 0L);
				if(slot >= 1 && slot <= 4)
				{
					sendQueueControlCmd("PEER_LEFT " + (slot - 1) + " " + Long.toHexString(sid & 0xFFFFFFFFL));
				}
			}
		});
	}
}
