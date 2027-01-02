package com.virtualapplications.play;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.net.Uri;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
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
	private static final String ISO_FILENAME = "gsd1dvd0.iso";
	private static final byte[] PS2_MC_MAGIC = "Sony PS2 Memory Card Format ".getBytes(StandardCharsets.US_ASCII);
	private static final long MAX_DONGLE_BYTES = 64L * 1024L * 1024L;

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

	public static String findRawDonglePath(String gameId)
	{
		String path = BootablesInterop.findArcadeRomFile(gameId, DONGLE_FILENAME);
		if(path != null && !path.isEmpty()) return path;
		path = BootablesInterop.findArcadeRomFile("", gameId + ".ps2");
		if(path != null && !path.isEmpty()) return path;
		path = BootablesInterop.findArcadeRomFileByExtension(gameId, ".ps2");
		if(path != null && !path.isEmpty()) return path;
		path = BootablesInterop.findArcadeRomFileByExtension("", ".ps2");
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

	public static String findIsoPath(String gameId)
	{
		String path = BootablesInterop.findArcadeRomFile(gameId, ISO_FILENAME);
		if(path != null && !path.isEmpty()) return path;
		path = BootablesInterop.findArcadeRomFileByExtension(gameId, ".iso");
		if(path != null && !path.isEmpty()) return path;
		path = BootablesInterop.findArcadeRomFile("", ISO_FILENAME);
		if(path != null && !path.isEmpty()) return path;
		path = BootablesInterop.findArcadeRomFileByExtension("", ".iso");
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
		if(findDongleZipPath(gameId) == null && findRawDonglePath(gameId) == null)
		{
			missing.add(gameId + ".zip (or " + gameId + "/*.ps2)");
		}
		if(findChdPath(gameId) == null && findIsoPath(gameId) == null)
		{
			missing.add(gameId + "/" + CHD_FILENAME + " (or " + gameId + "/*.iso)");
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

	private static void readChannelFully(FileChannel ch, long pos, byte[] dst, int len) throws IOException
	{
		ch.position(pos);
		ByteBuffer bb = ByteBuffer.wrap(dst, 0, len);
		while(bb.hasRemaining())
		{
			int n = ch.read(bb);
			if(n < 0) break;
		}
	}

	private static byte[] readIsoDigestFromChannel(FileChannel ch, String isoPath) throws Exception
	{
		long fileSize = ch.size();
		if(fileSize < 17L * 2048L)
		{
			throw new IOException("ISO file is too small: " + isoPath);
		}
		MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
		sha256.update(("iso:" + fileSize + ":").getBytes(StandardCharsets.US_ASCII));

		byte[] pvd = new byte[4096];
		int pvdLen = (int)Math.min(4096L, fileSize - 16L * 2048L);
		readChannelFully(ch, 16L * 2048L, pvd, pvdLen);
		if(pvdLen < 6 || pvd[0] != 1 || pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' || pvd[4] != '0' || pvd[5] != '1')
		{
			throw new IOException("Invalid ISO9660 header: " + isoPath);
		}
		sha256.update(pvd, 0, pvdLen);

		byte[] buf = new byte[65536];
		if(fileSize <= 65536L)
		{
			int n = (int)fileSize;
			readChannelFully(ch, 0L, buf, n);
			sha256.update(buf, 0, n);
		}
		else
		{
			for(int i = 0; i < 16; i++)
			{
				long off = ((fileSize - 65536L) * i) / 15L;
				readChannelFully(ch, off, buf, 65536);
				sha256.update(buf, 0, 65536);
			}
		}
		return sha256.digest();
	}

	private static byte[] readIsoDigest(Context ctx, String isoPath) throws Exception
	{
		if(isoPath.startsWith("content:/"))
		{
			String normalizedUri = isoPath.startsWith("content://")
					? isoPath
					: ("content://" + isoPath.substring("content:/".length()));
			try(AssetFileDescriptor afd = ctx.getContentResolver().openAssetFileDescriptor(Uri.parse(normalizedUri), "r"))
			{
				if(afd == null)
				{
					throw new IOException("Unable to open ISO URI: " + normalizedUri);
				}
				try(FileInputStream fis = new FileInputStream(afd.getFileDescriptor()))
				{
					return readIsoDigestFromChannel(fis.getChannel(), normalizedUri);
				}
			}
		}
		try(RandomAccessFile raf = new RandomAccessFile(isoPath, "r"))
		{
			return readIsoDigestFromChannel(raf.getChannel(), isoPath);
		}
	}

	private static byte[] readRawDongleDigest(Context ctx, String donglePath) throws Exception
	{
		try(InputStream is = openRomStream(ctx, donglePath))
		{
			MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
			byte[] buf = new byte[65536];
			int firstRead = 0;
			while(firstRead < PS2_MC_MAGIC.length)
			{
				int n = is.read(buf, firstRead, buf.length - firstRead);
				if(n < 0) break;
				firstRead += n;
			}
			if(firstRead < PS2_MC_MAGIC.length)
			{
				throw new IOException("PS2 dongle file is too small: " + donglePath);
			}
			for(int i = 0; i < PS2_MC_MAGIC.length; i++)
			{
				if(buf[i] != PS2_MC_MAGIC[i])
				{
					throw new IOException("Invalid PS2 dongle header: " + donglePath);
				}
			}
			sha256.update(buf, 0, firstRead);
			long total = firstRead;
			int n;
			while((n = is.read(buf)) > 0)
			{
				total += n;
				if(total > MAX_DONGLE_BYTES)
				{
					throw new IOException("PS2 dongle file exceeds max size: " + donglePath);
				}
				sha256.update(buf, 0, n);
			}
			return sha256.digest();
		}
	}

	public static String computeRomHash(Context ctx, String gameId) throws Exception
	{
		if(!isSupportedGame(gameId))
		{
			throw new IllegalArgumentException("Unsupported game: " + gameId);
		}
		String zipPath = findDongleZipPath(gameId);
		String rawDonglePath = (zipPath == null) ? findRawDonglePath(gameId) : null;
		String chdPath = findChdPath(gameId);
		String isoPath = (chdPath == null) ? findIsoPath(gameId) : null;
		if((zipPath == null && rawDonglePath == null) || (chdPath == null && isoPath == null))
		{
			throw new IOException("Missing ROM files for " + gameId);
		}

		byte[] discDigest = (chdPath != null) ? readChdDigest(ctx, chdPath) : readIsoDigest(ctx, isoPath);
		byte[] dongleDigest = (zipPath != null) ? readDongleDigest(ctx, zipPath) : readRawDongleDigest(ctx, rawDonglePath);

		MessageDigest h = MessageDigest.getInstance("SHA-256");
		h.update((chdPath != null ? "chd:" : "iso:").getBytes(StandardCharsets.US_ASCII));
		h.update(discDigest);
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
		File bak = new File(savesDir, gameId + ".backupram.lobby_bak");
		if(dest.isFile() && !bak.isFile())
		{
			copyFileBytes(dest, bak);
		}
		try(FileOutputStream fos = new FileOutputStream(dest))
		{
			fos.write(data);
		}
	}

	private static void copyFileBytes(File src, File dst) throws IOException
	{
		byte[] buf = new byte[8192];
		try(FileInputStream fis = new FileInputStream(src);
		    FileOutputStream fos = new FileOutputStream(dst))
		{
			int n;
			while((n = fis.read(buf)) > 0)
			{
				fos.write(buf, 0, n);
			}
		}
	}

	public static void restoreBackupRam(String gameId)
	{
		if(!isSupportedGame(gameId)) return;
		File savesDir = new File(NativeInterop.getBaseDataPath(), "arcadesaves");
		File dest = new File(savesDir, gameId + ".backupram");
		File bak = new File(savesDir, gameId + ".backupram.lobby_bak");
		if(bak.isFile())
		{
			try
			{
				copyFileBytes(bak, dest);
				//noinspection ResultOfMethodCallIgnored
				bak.delete();
			}
			catch(IOException ignored)
			{
			}
			return;
		}
		if(!dest.isFile()) return;
		long maxOffset = Math.max(BACKUPRAM_CABINET_ID_OFFSET, BACKUPRAM_CONN_NUM_OFFSET);
		try(RandomAccessFile raf = new RandomAccessFile(dest, "rw"))
		{
			if(raf.length() <= maxOffset) return;
			raf.seek(BACKUPRAM_CABINET_ID_OFFSET);
			raf.write(0);
			raf.seek(BACKUPRAM_CONN_NUM_OFFSET);
			raf.write(0);
		}
		catch(IOException ignored)
		{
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
