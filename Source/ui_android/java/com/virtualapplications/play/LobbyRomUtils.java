package com.virtualapplications.play;

import android.content.Context;
import android.content.res.AssetManager;
import android.net.Uri;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

public class LobbyRomUtils
{
	public static final String[] SUPPORTED_GAMES = new String[]{"gundzaft2", "gundzaft2p", "gundzaft2pf"};
	public static final String DEFAULT_GAME = "gundzaft2";
	private static final Set<String> HASHED_GAMES = new HashSet<>(Arrays.asList("gundzaft2", "gundzaft2p", "gundzaft2pf"));

	private static final String DONGLE_FILENAME = "gsd1vera.ic002";
	private static final String CHD_FILENAME = "gsd1dvd0.chd";

	public static final int[] DAMAGE_LEVELS = new int[]{1, 2, 3, 4};
	public static final int DEFAULT_DAMAGE_LEVEL = 2;
	public static final int[] TIMER_OPTIONS = new int[]{120, 150, 180, 210};
	public static final int DEFAULT_TIMER = 180;

	private static final int BACKUPRAM_DAMAGE_OFFSET = 0x160C;
	private static final int BACKUPRAM_TIMER_OFFSET = 0x1610;
	private static final int BACKUPRAM_CABINET_ID_OFFSET = 0x1618;
	private static final int BACKUPRAM_CONN_NUM_OFFSET = 0x161C;
	private static final Map<Integer, Integer> TIMER_VALUES = new HashMap<>();

	static
	{
		TIMER_VALUES.put(120, 0);
		TIMER_VALUES.put(150, 1);
		TIMER_VALUES.put(180, 2);
		TIMER_VALUES.put(210, 3);
	}

	public static boolean isSupportedGame(String gameId)
	{
		if(gameId == null) return false;
		for(String g : SUPPORTED_GAMES)
		{
			if(g.equals(gameId)) return true;
		}
		return false;
	}

	public static boolean usesRomHash(String gameId)
	{
		return gameId != null && HASHED_GAMES.contains(gameId);
	}

	public static String findDongleZipPath(String gameId)
	{
		String path = BootablesInterop.findArcadeRomFile("", gameId + ".zip");
		return (path != null && !path.isEmpty()) ? path : null;
	}

	public static String findChdPath(String gameId)
	{
		String path = BootablesInterop.findArcadeRomFile(gameId, CHD_FILENAME);
		if(path != null && !path.isEmpty()) return path;
		// Fallback to flat layout (matching NamcoSys246Driver on Android)
		path = BootablesInterop.findArcadeRomFile("", CHD_FILENAME);
		return (path != null && !path.isEmpty()) ? path : null;
	}

	public static List<String> getMissingRomFiles(String gameId)
	{
		List<String> missing = new ArrayList<>();
		if(!isSupportedGame(gameId))
		{
			missing.add(gameId);
			return missing;
		}
		if(findDongleZipPath(gameId) == null)
		{
			missing.add(gameId + ".zip");
		}
		if(findChdPath(gameId) == null)
		{
			missing.add(gameId + "/" + CHD_FILENAME);
		}
		return missing;
	}

	public static List<String> getInstalledGames()
	{
		List<String> installed = new ArrayList<>();
		for(String gameId : SUPPORTED_GAMES)
		{
			if(getMissingRomFiles(gameId).isEmpty())
			{
				installed.add(gameId);
			}
		}
		return installed;
	}

	private static InputStream openRomStream(Context ctx, String pathOrUri) throws IOException
	{
		if(pathOrUri.startsWith("content:/"))
		{
			String normalizedUri = pathOrUri.startsWith("content://")
					? pathOrUri
					: ("content://" + pathOrUri.substring("content:/".length()));
			InputStream is = ctx.getContentResolver().openInputStream(Uri.parse(normalizedUri));
			if(is == null)
			{
				throw new IOException("Unable to open ROM URI: " + normalizedUri);
			}
			return is;
		}
		return new FileInputStream(pathOrUri);
	}

	private static boolean anyNonZero(byte[] bytes)
	{
		for(byte b : bytes)
		{
			if(b != 0) return true;
		}
		return false;
	}

	private static byte[] readChdDigest(Context ctx, String chdPath) throws IOException
	{
		byte[] header = new byte[124];
		int total = 0;
		try(InputStream is = openRomStream(ctx, chdPath))
		{
			while(total < header.length)
			{
				int n = is.read(header, total, header.length - total);
				if(n < 0) break;
				total += n;
			}
		}

		if(total < 76 || !"MComprHD".equals(new String(header, 0, 8, StandardCharsets.US_ASCII)))
		{
			throw new IOException("Invalid CHD file header: " + chdPath);
		}

		ByteBuffer bb = ByteBuffer.wrap(header, 8, 8).order(ByteOrder.BIG_ENDIAN);
		int length = bb.getInt();
		int version = bb.getInt();
		int expectedLength;
		switch(version)
		{
		case 1: expectedLength = 76; break;
		case 2: expectedLength = 80; break;
		case 3: expectedLength = 120; break;
		case 4: expectedLength = 108; break;
		case 5: expectedLength = 124; break;
		default:
			throw new IOException("Unsupported CHD header version: v" + version);
		}
		if(length != expectedLength || total < length)
		{
			throw new IOException("Unsupported or truncated CHD header (v" + version + ", len=" + length + ")");
		}

		byte[] digest;
		if(version == 5)
		{
			digest = Arrays.copyOfRange(header, 64, 84);
			if(!anyNonZero(digest)) digest = Arrays.copyOfRange(header, 84, 104);
		}
		else if(version == 4)
		{
			digest = Arrays.copyOfRange(header, 88, 108);
			if(!anyNonZero(digest)) digest = Arrays.copyOfRange(header, 48, 68);
		}
		else if(version == 3)
		{
			digest = Arrays.copyOfRange(header, 80, 100);
		}
		else
		{
			digest = Arrays.copyOfRange(header, 44, 60);
		}

		if(!anyNonZero(digest))
		{
			throw new IOException("CHD header contains an empty checksum");
		}
		return digest;
	}

	private static byte[] readDongleDigest(Context ctx, String zipPath) throws Exception
	{
		try(InputStream raw = openRomStream(ctx, zipPath);
		    ZipInputStream zis = new ZipInputStream(raw))
		{
			ZipEntry entry;
			while((entry = zis.getNextEntry()) != null)
			{
				if(entry.isDirectory()) continue;
				String name = entry.getName().replace('\\', '/');
				int slash = name.lastIndexOf('/');
				String base = (slash >= 0 ? name.substring(slash + 1) : name).toLowerCase(Locale.US);
				if(DONGLE_FILENAME.equals(base))
				{
					MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
					byte[] buf = new byte[65536];
					int n;
					while((n = zis.read(buf)) > 0)
					{
						sha256.update(buf, 0, n);
					}
					return sha256.digest();
				}
			}
		}
		throw new IOException("Missing " + DONGLE_FILENAME + " inside ROM archive");
	}

	public static String computeRomHash(Context ctx, String gameId) throws Exception
	{
		if(!isSupportedGame(gameId))
		{
			throw new IllegalArgumentException("Unsupported game: " + gameId);
		}
		String zipPath = findDongleZipPath(gameId);
		String chdPath = findChdPath(gameId);
		if(zipPath == null || chdPath == null)
		{
			throw new IOException("Missing ROM files for " + gameId);
		}

		byte[] chdDigest = readChdDigest(ctx, chdPath);
		byte[] dongleDigest = readDongleDigest(ctx, zipPath);

		MessageDigest h = MessageDigest.getInstance("SHA-256");
		h.update("chd:".getBytes(StandardCharsets.US_ASCII));
		h.update(chdDigest);
		h.update("|dongle:".getBytes(StandardCharsets.US_ASCII));
		h.update(dongleDigest);

		byte[] full = h.digest();
		StringBuilder sb = new StringBuilder(8);
		for(int i = 0; i < 4; i++)
		{
			sb.append(String.format(Locale.US, "%02x", full[i] & 0xFF));
		}
		return sb.toString();
	}

	public static String getRomHashSafe(Context ctx, String gameId)
	{
		try
		{
			return computeRomHash(ctx, gameId);
		}
		catch(Exception e)
		{
			return null;
		}
	}

	public static void copyPatchedBackupRam(Context ctx, int slot, int roomSize, String gameId, int damageLevel, int timer) throws IOException
	{
		if(!isSupportedGame(gameId))
		{
			throw new IllegalArgumentException("Unsupported game: " + gameId);
		}
		if(roomSize < 1 || roomSize > 4)
		{
			throw new IllegalArgumentException("Invalid room size: " + roomSize);
		}
		if(slot < 1 || slot > roomSize)
		{
			throw new IllegalArgumentException("Invalid slot " + slot + " for " + roomSize + "p room");
		}
		if(damageLevel < 1 || damageLevel > 4)
		{
			throw new IllegalArgumentException("Invalid damage level: " + damageLevel);
		}
		Integer timerByte = TIMER_VALUES.get(timer);
		if(timerByte == null)
		{
			throw new IllegalArgumentException("Invalid timer: " + timer);
		}

		AssetManager assets = ctx.getAssets();
		String primaryPath = "backupram/" + gameId + ".backupram";
		String fallbackPath = "backupram/" + DEFAULT_GAME + ".backupram";

		byte[] data;
		try(InputStream is = openAssetWithFallback(assets, primaryPath, fallbackPath))
		{
			ByteArrayOutputStream baos = new ByteArrayOutputStream();
			byte[] buf = new byte[4096];
			int n;
			while((n = is.read(buf)) > 0)
			{
				baos.write(buf, 0, n);
			}
			data = baos.toByteArray();
		}

		int maxOffset = Math.max(
				Math.max(BACKUPRAM_DAMAGE_OFFSET, BACKUPRAM_TIMER_OFFSET),
				Math.max(BACKUPRAM_CABINET_ID_OFFSET, BACKUPRAM_CONN_NUM_OFFSET)
		);
		if(data.length <= maxOffset)
		{
			throw new IOException("Invalid backupram asset size (" + data.length + " bytes)");
		}

		data[BACKUPRAM_DAMAGE_OFFSET] = (byte)(damageLevel - 1);
		data[BACKUPRAM_TIMER_OFFSET] = (byte)timerByte.intValue();
		data[BACKUPRAM_CABINET_ID_OFFSET] = (byte)(slot - 1);
		data[BACKUPRAM_CONN_NUM_OFFSET] = (byte)(roomSize - 1);

		File savesDir = new File(NativeInterop.getBaseDataPath(), "arcadesaves");
		if(!savesDir.exists() && !savesDir.mkdirs())
		{
			throw new IOException("Failed to create arcadesaves directory: " + savesDir.getAbsolutePath());
		}

		File dest = new File(savesDir, gameId + ".backupram");
		try(FileOutputStream fos = new FileOutputStream(dest))
		{
			fos.write(data);
		}
	}

	private static InputStream openAssetWithFallback(AssetManager assets, String primary, String fallback) throws IOException
	{
		try
		{
			return assets.open(primary);
		}
		catch(IOException e)
		{
			if(!primary.equals(fallback))
			{
				return assets.open(fallback);
			}
			throw e;
		}
	}
}
