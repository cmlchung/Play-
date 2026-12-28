package com.virtualapplications.play;

import org.json.JSONArray;
import org.json.JSONObject;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Deque;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.Random;

/**
 * Direct UDP peer prober active while in a Direct P2P room (closed before Play! launches).
 * Wire-compatible with gsd-lobby-client's Python P2PProber (<4sBBHQ, magic "GSDP").
 */
public class LobbyP2PProber
{
	public interface Listener
	{
		void onUpdate(String roomId, JSONObject bySlot, JSONObject reportById);
	}

	private static final int P2P_DEFAULT_PORT = 12460;
	private static final int P2P_MAX_NODES = 4;
	private static final byte[] MAGIC = new byte[]{'G', 'S', 'D', 'P'};
	private static final byte PKT_PING = 1;
	private static final byte PKT_PONG = 2;
	private static final byte PKT_VERSION = 1;
	private static final int PKT_SIZE = 16;
	private static final int SAMPLE_WINDOW = 5;
	private static final long PROBE_INTERVAL_MS = 1500;
	private static final long UNREACHABLE_AFTER_MS = 4500;

	private static final class PeerState
	{
		final String id;
		int slot;
		final String host;
		final Integer port;
		final Deque<Double> samples = new ArrayDeque<>();
		Integer rttMs;
		Integer rttP75Ms;
		int sentCount;
		long lastPongNs;
		String status = "probing";

		PeerState(String id, int slot, String host, Integer port)
		{
			this.id = id;
			this.slot = slot;
			this.host = host;
			this.port = port;
		}
	}

	private static final class InflightEntry
	{
		final String peerId;
		final long sentAtNs;

		InflightEntry(String peerId, long sentAtNs)
		{
			this.peerId = peerId;
			this.sentAtNs = sentAtNs;
		}
	}

	private static final class ReportedSummary
	{
		final String status;
		final Integer rttMs;

		ReportedSummary(String status, Integer rttMs)
		{
			this.status = status;
			this.rttMs = rttMs;
		}
	}

	private final Listener listener;
	private final Object lock = new Object();
	private final Object wakeupLock = new Object();
	private final Random random = new Random();

	private volatile boolean stopped = true;
	private DatagramSocket sock;
	private int localPort;
	private Thread rxThread;
	private Thread txThread;
	private String roomId;
	private int selfSlot;
	private Map<String, PeerState> peers = new HashMap<>();
	private final Map<String, InflightEntry> inflight = new HashMap<>();
	private Map<String, ReportedSummary> lastReported = new HashMap<>();
	private int seq;

	public LobbyP2PProber(Listener listener)
	{
		this.listener = listener;
	}

	public static class HostPort
	{
		public final String host;
		public final Integer port;

		public HostPort(String host, Integer port)
		{
			this.host = host;
			this.port = port;
		}
	}

	public static HostPort parseTargetHostPort(String entry)
	{
		String cleaned = entry == null ? "" : entry.trim();
		if(cleaned.isEmpty())
		{
			return new HostPort("", null);
		}
		if(cleaned.startsWith("["))
		{
			int close = cleaned.indexOf(']');
			if(close > 0)
			{
				String host = cleaned.substring(1, close);
				if(close + 1 < cleaned.length() && cleaned.charAt(close + 1) == ':')
				{
					Integer port = tryParsePort(cleaned.substring(close + 2));
					return new HostPort(host, port);
				}
				return new HostPort(host, null);
			}
		}
		int firstColon = cleaned.indexOf(':');
		int lastColon = cleaned.lastIndexOf(':');
		if(firstColon >= 0 && firstColon == lastColon)
		{
			String host = cleaned.substring(0, lastColon);
			Integer port = tryParsePort(cleaned.substring(lastColon + 1));
			if(port != null)
			{
				return new HostPort(host, port);
			}
		}
		return new HostPort(cleaned, null);
	}

	private static Integer tryParsePort(String raw)
	{
		if(raw == null || raw.isEmpty()) return null;
		for(int i = 0; i < raw.length(); i++)
		{
			char c = raw.charAt(i);
			if(c < '0' || c > '9') return null;
		}
		try
		{
			int p = Integer.parseInt(raw);
			return (p >= 1 && p <= 65535) ? p : null;
		}
		catch(NumberFormatException e)
		{
			return null;
		}
	}

	private DatagramSocket bindSocket(Integer preferredPort) throws Exception
	{
		List<Integer> candidates = new ArrayList<>();
		if(preferredPort != null && preferredPort >= 1 && preferredPort <= 65535)
		{
			candidates.add(preferredPort);
		}
		int cfgPort = 0;
		try
		{
			cfgPort = SettingsManager.getPreferenceInteger("ps2.arcade.ethernet.port");
		}
		catch(Throwable ignored)
		{
		}
		if(cfgPort >= 1 && cfgPort <= 65535 && !candidates.contains(cfgPort))
		{
			candidates.add(cfgPort);
		}
		for(int off = 0; off < P2P_MAX_NODES; off++)
		{
			int p = P2P_DEFAULT_PORT + off;
			if(!candidates.contains(p)) candidates.add(p);
		}
		candidates.add(0);

		Exception lastErr = null;
		for(int port : candidates)
		{
			DatagramSocket s = null;
			try
			{
				s = new DatagramSocket(null);
				s.setReuseAddress(true);
				s.bind(new InetSocketAddress("0.0.0.0", port));
				s.setSoTimeout(200);
				return s;
			}
			catch(Exception e)
			{
				lastErr = e;
				if(s != null)
				{
					try
					{
						s.close();
					}
					catch(Exception ignored)
					{
					}
				}
			}
		}
		throw new Exception("Failed to bind P2P probe socket", lastErr);
	}

	public void startOrUpdate(String newRoomId, int newSelfSlot, String selfTarget, JSONArray peersArr)
	{
		HostPort selfHp = parseTargetHostPort(selfTarget);
		boolean needRebind = false;
		synchronized(lock)
		{
			if(sock == null || !newRoomId.equals(roomId))
			{
				needRebind = true;
			}
			else if(selfHp.port != null && selfHp.port != localPort)
			{
				needRebind = true;
			}
		}

		if(needRebind)
		{
			stop();
			DatagramSocket bound;
			try
			{
				bound = bindSocket(selfHp.port);
			}
			catch(Exception e)
			{
				return;
			}
			synchronized(lock)
			{
				stopped = false;
				sock = bound;
				localPort = bound.getLocalPort();
				roomId = newRoomId;
				selfSlot = newSelfSlot;
				peers = new HashMap<>();
				inflight.clear();
				lastReported = new HashMap<>();
			}
		}

		synchronized(lock)
		{
			roomId = newRoomId;
			selfSlot = newSelfSlot;
			Map<String, PeerState> nextPeers = new HashMap<>();
			if(peersArr != null)
			{
				for(int i = 0; i < peersArr.length(); i++)
				{
					JSONObject p = peersArr.optJSONObject(i);
					if(p == null) continue;
					String pid = p.optString("id", "");
					int slot = p.optInt("slot", -1);
					String target = p.optString("target", "").trim();
					if(pid.isEmpty() || slot <= 0 || target.isEmpty()) continue;

					HostPort hp = parseTargetHostPort(target);
					PeerState prev = peers.get(pid);
					if(prev != null && prev.host.equals(hp.host) &&
							((prev.port == null && hp.port == null) || (prev.port != null && prev.port.equals(hp.port))))
					{
						prev.slot = slot;
						nextPeers.put(pid, prev);
					}
					else
					{
						nextPeers.put(pid, new PeerState(pid, slot, hp.host, hp.port));
					}
				}
			}
			peers = nextPeers;

			if(rxThread == null || !rxThread.isAlive())
			{
				rxThread = new Thread(this::rxLoop, "GsdP2PRx");
				rxThread.setDaemon(true);
				rxThread.start();
			}
			if(txThread == null || !txThread.isAlive())
			{
				txThread = new Thread(this::txLoop, "GsdP2PTx");
				txThread.setDaemon(true);
				txThread.start();
			}
		}

		synchronized(wakeupLock)
		{
			wakeupLock.notifyAll();
		}
		emitIfChanged(true);
	}

	public void stop()
	{
		stopped = true;
		synchronized(wakeupLock)
		{
			wakeupLock.notifyAll();
		}
		DatagramSocket s;
		Thread rx;
		Thread tx;
		synchronized(lock)
		{
			s = sock;
			sock = null;
			localPort = 0;
			roomId = null;
			selfSlot = 0;
			peers = new HashMap<>();
			inflight.clear();
			lastReported = new HashMap<>();
			rx = rxThread;
			tx = txThread;
			rxThread = null;
			txThread = null;
		}
		if(s != null)
		{
			try
			{
				s.close();
			}
			catch(Exception ignored)
			{
			}
		}
		Thread cur = Thread.currentThread();
		for(Thread th : new Thread[]{rx, tx})
		{
			if(th != null && th.isAlive() && th != cur)
			{
				try
				{
					th.join(300);
				}
				catch(InterruptedException ignored)
				{
				}
			}
		}
	}

	private static byte[] packPacket(byte pktType, int seqNum, long token)
	{
		ByteBuffer buf = ByteBuffer.allocate(PKT_SIZE).order(ByteOrder.LITTLE_ENDIAN);
		buf.put(MAGIC);
		buf.put(pktType);
		buf.put(PKT_VERSION);
		buf.putShort((short)(seqNum & 0xFFFF));
		buf.putLong(token);
		return buf.array();
	}

	private List<InetSocketAddress> peerDestinations(String host, Integer port, int myLocalPort)
	{
		List<InetSocketAddress> list = new ArrayList<>();
		try
		{
			InetAddress addr = InetAddress.getByName(host);
			if(port != null)
			{
				list.add(new InetSocketAddress(addr, port));
			}
			else if("127.0.0.1".equals(host))
			{
				for(int off = 0; off < P2P_MAX_NODES; off++)
				{
					int p = P2P_DEFAULT_PORT + off;
					if(p != myLocalPort)
					{
						list.add(new InetSocketAddress(addr, p));
					}
				}
			}
			else
			{
				list.add(new InetSocketAddress(addr, P2P_DEFAULT_PORT));
			}
		}
		catch(Exception ignored)
		{
		}
		return list;
	}

	private void sendPings()
	{
		long nowNs = System.nanoTime();
		DatagramSocket s;
		List<DatagramPacket> packets = new ArrayList<>();
		synchronized(lock)
		{
			s = sock;
			if(s == null || peers.isEmpty()) return;

			Iterator<Map.Entry<String, InflightEntry>> it = inflight.entrySet().iterator();
			while(it.hasNext())
			{
				Map.Entry<String, InflightEntry> e = it.next();
				if((nowNs - e.getValue().sentAtNs) > 5_000_000_000L)
				{
					it.remove();
				}
			}

			for(PeerState peer : peers.values())
			{
				seq = (seq + 1) & 0xFFFF;
				long token = random.nextLong();
				byte[] pkt = packPacket(PKT_PING, seq, token);
				inflight.put(seq + ":" + token, new InflightEntry(peer.id, nowNs));
				peer.sentCount++;
				if(peer.sentCount >= 3 &&
						(peer.lastPongNs == 0L || (nowNs - peer.lastPongNs) > UNREACHABLE_AFTER_MS * 1_000_000L))
				{
					peer.status = "unreachable";
					peer.rttMs = null;
					peer.rttP75Ms = null;
					peer.samples.clear();
				}
				for(InetSocketAddress dst : peerDestinations(peer.host, peer.port, localPort))
				{
					packets.add(new DatagramPacket(pkt, pkt.length, dst));
				}
			}
		}

		for(DatagramPacket dp : packets)
		{
			try
			{
				s.send(dp);
			}
			catch(Exception ignored)
			{
			}
		}
	}

	private void txLoop()
	{
		long[] initialWaits = new long[]{50, 350};
		for(long waitMs : initialWaits)
		{
			if(waitOrStop(waitMs)) return;
			sendPings();
			emitIfChanged(false);
		}
		while(!stopped)
		{
			if(waitOrStop(PROBE_INTERVAL_MS)) return;
			sendPings();
			emitIfChanged(false);
		}
	}

	private boolean waitOrStop(long ms)
	{
		synchronized(wakeupLock)
		{
			if(stopped) return true;
			try
			{
				wakeupLock.wait(ms);
			}
			catch(InterruptedException ignored)
			{
			}
			return stopped;
		}
	}

	private void rxLoop()
	{
		byte[] buf = new byte[256];
		while(!stopped)
		{
			DatagramSocket s;
			synchronized(lock)
			{
				s = sock;
			}
			if(s == null) return;

			DatagramPacket dp = new DatagramPacket(buf, buf.length);
			try
			{
				s.receive(dp);
			}
			catch(SocketTimeoutException e)
			{
				continue;
			}
			catch(Exception e)
			{
				return;
			}

			if(dp.getLength() != PKT_SIZE) continue;
			ByteBuffer bb = ByteBuffer.wrap(dp.getData(), dp.getOffset(), PKT_SIZE).order(ByteOrder.LITTLE_ENDIAN);
			byte[] m = new byte[4];
			bb.get(m);
			byte pktType = bb.get();
			byte ver = bb.get();
			int pktSeq = bb.getShort() & 0xFFFF;
			long token = bb.getLong();

			if(!Arrays.equals(m, MAGIC) || ver != PKT_VERSION) continue;

			if(pktType == PKT_PING)
			{
				byte[] reply = packPacket(PKT_PONG, pktSeq, token);
				try
				{
					s.send(new DatagramPacket(reply, reply.length, dp.getSocketAddress()));
				}
				catch(Exception ignored)
				{
				}
			}
			else if(pktType == PKT_PONG)
			{
				long nowNs = System.nanoTime();
				boolean updated = false;
				synchronized(lock)
				{
					InflightEntry info = inflight.remove(pktSeq + ":" + token);
					if(info != null)
					{
						PeerState peer = peers.get(info.peerId);
						if(peer != null)
						{
							double rttMs = Math.max(0.0, (nowNs - info.sentAtNs) / 1_000_000.0);
							if(peer.samples.size() >= SAMPLE_WINDOW)
							{
								peer.samples.removeFirst();
							}
							peer.samples.addLast(rttMs);
							List<Double> ordered = new ArrayList<>(peer.samples);
							Collections.sort(ordered);
							double median = ordered.get(ordered.size() / 2);
							int p75Idx = Math.min(ordered.size() - 1, (int)((ordered.size() - 1) * 0.75));
							double p75 = ordered.get(p75Idx);
							peer.rttMs = (int)Math.round(median);
							peer.rttP75Ms = (int)Math.round(p75);
							peer.lastPongNs = nowNs;
							peer.status = "ok";
							updated = true;
						}
					}
				}
				if(updated)
				{
					emitIfChanged(false);
				}
			}
		}
	}

	private void emitIfChanged(boolean force)
	{
		String curRoomId;
		JSONObject bySlot = new JSONObject();
		JSONObject reportById = new JSONObject();

		synchronized(lock)
		{
			curRoomId = roomId;
			if(curRoomId == null) return;
			boolean changed = force;
			Map<String, ReportedSummary> nextReported = new HashMap<>();

			try
			{
				for(PeerState peer : peers.values())
				{
					JSONObject slotObj = new JSONObject();
					slotObj.put("status", peer.status);
					slotObj.put("rttMs", peer.rttMs == null ? JSONObject.NULL : peer.rttMs);
					bySlot.put(String.valueOf(peer.slot), slotObj);

					if("ok".equals(peer.status) && peer.rttMs != null)
					{
						JSONObject rep = new JSONObject();
						rep.put("rttMs", peer.rttMs);
						rep.put("rttP75Ms", peer.rttP75Ms == null ? peer.rttMs : peer.rttP75Ms);
						reportById.put(peer.id, rep);
					}
					else
					{
						reportById.put(peer.id, JSONObject.NULL);
					}

					nextReported.put(peer.id, new ReportedSummary(peer.status, peer.rttMs));
					ReportedSummary prev = lastReported.get(peer.id);
					if(prev == null || !prev.status.equals(peer.status))
					{
						changed = true;
					}
					else if((prev.rttMs == null) != (peer.rttMs == null))
					{
						changed = true;
					}
					else if(prev.rttMs != null && peer.rttMs != null && Math.abs(prev.rttMs - peer.rttMs) >= 5)
					{
						changed = true;
					}
				}
			}
			catch(Exception ignored)
			{
			}

			if(!nextReported.keySet().equals(lastReported.keySet()))
			{
				changed = true;
			}
			if(!changed) return;
			lastReported = nextReported;
		}

		if(listener != null)
		{
			listener.onUpdate(curRoomId, bySlot, reportById);
		}
	}
}
