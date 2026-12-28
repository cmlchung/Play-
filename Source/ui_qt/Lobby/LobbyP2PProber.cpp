#include "LobbyP2PProber.h"

#include "AppConfig.h"
#include "PS2VM_Preferences.h"

#include <QHostInfo>
#include <QRandomGenerator>
#include <QTimer>
#include <QUdpSocket>
#include <algorithm>
#include <cmath>
#include <cstring>

static constexpr int P2P_DEFAULT_PORT = 12460;
static constexpr int P2P_MAX_NODES = 4;
static constexpr uint8_t PKT_PING = 1;
static constexpr uint8_t PKT_PONG = 2;
static constexpr uint8_t PKT_VERSION = 1;
static constexpr int PKT_SIZE = 16;
static constexpr size_t SAMPLE_WINDOW = 5;
static constexpr int PROBE_INTERVAL_MS = 1500;
static constexpr qint64 UNREACHABLE_AFTER_MS = 4500;

LobbyP2PProber::LobbyP2PProber(QObject* parent)
    : QObject(parent)
    , m_probeTimer(new QTimer(this))
{
	m_clock.start();
	m_probeTimer->setInterval(PROBE_INTERVAL_MS);
	connect(m_probeTimer, &QTimer::timeout, this, &LobbyP2PProber::sendPings);
}

LobbyP2PProber::~LobbyP2PProber()
{
	stop();
}

LobbyP2PProber::HostPort LobbyP2PProber::parseTargetHostPort(const QString& entry)
{
	HostPort out;
	const QString cleaned = entry.trimmed();
	if(cleaned.isEmpty()) return out;

	if(cleaned.startsWith('['))
	{
		const int close = cleaned.indexOf(']');
		if(close > 0)
		{
			out.host = cleaned.mid(1, close - 1);
			if(close + 1 < cleaned.size() && cleaned[close + 1] == ':')
			{
				bool ok = false;
				const int p = cleaned.mid(close + 2).toInt(&ok);
				if(ok && p >= 1 && p <= 65535) out.port = p;
			}
			return out;
		}
	}

	const int firstColon = cleaned.indexOf(':');
	const int lastColon = cleaned.lastIndexOf(':');
	if(firstColon >= 0 && firstColon == lastColon)
	{
		bool ok = false;
		const int p = cleaned.mid(lastColon + 1).toInt(&ok);
		if(ok && p >= 1 && p <= 65535)
		{
			out.host = cleaned.left(lastColon);
			out.port = p;
			return out;
		}
	}

	out.host = cleaned;
	return out;
}

bool LobbyP2PProber::isValidIpOrIpPort(const QString& entry)
{
	const QString cleaned = entry.trimmed();
	if(cleaned.isEmpty()) return false;
	QHostAddress direct;
	if(direct.setAddress(cleaned)) return true;
	const HostPort hp = parseTargetHostPort(cleaned);
	if(hp.port <= 0) return false;
	QHostAddress parsed;
	return parsed.setAddress(hp.host);
}

bool LobbyP2PProber::bindSocket(int preferredPort)
{
	QVector<int> candidates;
	auto addCandidate = [&](int p) {
		if(p >= 1 && p <= 65535 && !candidates.contains(p))
		{
			candidates.append(p);
		}
	};

	addCandidate(preferredPort);
	addCandidate(CAppConfig::GetInstance().GetPreferenceInteger(PREF_PS2_ARCADE_ETHERNET_PORT));
	for(int off = 0; off < P2P_MAX_NODES; ++off)
	{
		addCandidate(P2P_DEFAULT_PORT + off);
	}
	candidates.append(0);

	for(int port : candidates)
	{
		auto* sock = new QUdpSocket(this);
		if(sock->bind(QHostAddress::AnyIPv4, static_cast<quint16>(port), QAbstractSocket::ShareAddress | QAbstractSocket::ReuseAddressHint))
		{
			m_socket = sock;
			m_localPort = sock->localPort();
			connect(m_socket, &QUdpSocket::readyRead, this, &LobbyP2PProber::onReadyRead);
			return true;
		}
		delete sock;
	}
	return false;
}

void LobbyP2PProber::startOrUpdate(const QString& roomId, int selfSlot, const QString& selfTarget, const QJsonArray& peersArr)
{
	const HostPort selfHp = parseTargetHostPort(selfTarget);
	const bool needRebind = (!m_socket || roomId != m_roomId || (selfHp.port > 0 && selfHp.port != m_localPort));

	if(needRebind)
	{
		stop();
		if(!bindSocket(selfHp.port))
		{
			return;
		}
	}

	m_roomId = roomId;
	m_selfSlot = selfSlot;

	QMap<QString, PeerState> nextPeers;
	for(const QJsonValue& v : peersArr)
	{
		if(!v.isObject()) continue;
		const QJsonObject obj = v.toObject();
		const QString peerId = obj.value(QStringLiteral("id")).toString();
		const int slot = obj.value(QStringLiteral("slot")).toInt(0);
		const QString target = obj.value(QStringLiteral("target")).toString();
		if(peerId.isEmpty() || target.isEmpty()) continue;

		const HostPort hp = parseTargetHostPort(target);
		if(hp.host.isEmpty()) continue;

		auto existing = m_peers.find(peerId);
		if(existing != m_peers.end() && existing->host == hp.host && existing->port == hp.port)
		{
			PeerState ps = existing.value();
			ps.slot = slot;
			nextPeers.insert(peerId, ps);
		}
		else
		{
			PeerState ps;
			ps.id = peerId;
			ps.slot = slot;
			ps.host = hp.host;
			ps.port = hp.port;
			nextPeers.insert(peerId, ps);
		}
	}
	m_peers = nextPeers;
	m_lastReported.clear();

	if(!m_probeTimer->isActive())
	{
		m_probeTimer->start();
	}
	sendPings();
	emitUpdateIfChanged(true);
}

void LobbyP2PProber::stop()
{
	m_probeTimer->stop();
	if(m_socket)
	{
		m_socket->disconnect(this);
		m_socket->close();
		m_socket->deleteLater();
		m_socket = nullptr;
	}
	m_localPort = 0;
	m_roomId.clear();
	m_peers.clear();
	m_inflight.clear();
	m_lastReported.clear();
}

QByteArray LobbyP2PProber::packPacket(uint8_t pktType, uint16_t seqNum, uint64_t token)
{
	QByteArray buf(PKT_SIZE, 0);
	buf[0] = 'G';
	buf[1] = 'S';
	buf[2] = 'D';
	buf[3] = 'P';
	buf[4] = static_cast<char>(pktType);
	buf[5] = static_cast<char>(PKT_VERSION);
	buf[6] = static_cast<char>(seqNum & 0xFF);
	buf[7] = static_cast<char>((seqNum >> 8) & 0xFF);
	for(int i = 0; i < 8; ++i)
	{
		buf[8 + i] = static_cast<char>((token >> (i * 8)) & 0xFF);
	}
	return buf;
}

QVector<QPair<QHostAddress, quint16>> LobbyP2PProber::peerDestinations(const PeerState& peer) const
{
	QVector<QPair<QHostAddress, quint16>> out;
	QHostAddress addr;
	if(!addr.setAddress(peer.host))
	{
		const QHostInfo info = QHostInfo::fromName(peer.host);
		for(const QHostAddress& a : info.addresses())
		{
			if(a.protocol() == QAbstractSocket::IPv4Protocol)
			{
				addr = a;
				break;
			}
		}
	}
	if(addr.isNull()) return out;

	if(peer.port > 0)
	{
		out.append({addr, static_cast<quint16>(peer.port)});
	}
	else if(peer.host == QStringLiteral("127.0.0.1"))
	{
		for(int off = 0; off < P2P_MAX_NODES; ++off)
		{
			const quint16 p = static_cast<quint16>(P2P_DEFAULT_PORT + off);
			if(p != m_localPort)
			{
				out.append({addr, p});
			}
		}
	}
	else
	{
		out.append({addr, static_cast<quint16>(P2P_DEFAULT_PORT)});
	}
	return out;
}

void LobbyP2PProber::sendPings()
{
	if(!m_socket || m_peers.isEmpty()) return;

	const qint64 nowNs = m_clock.nsecsElapsed();
	const qint64 nowMs = nowNs / 1000000;

	// Prune stale inflight entries (> 5s)
	for(auto it = m_inflight.begin(); it != m_inflight.end();)
	{
		if((nowNs - it->sentAtNs) > 5000000000LL)
		{
			it = m_inflight.erase(it);
		}
		else
		{
			++it;
		}
	}

	bool changed = false;
	for(auto it = m_peers.begin(); it != m_peers.end(); ++it)
	{
		PeerState& peer = it.value();
		m_seq = static_cast<uint16_t>((m_seq + 1) & 0xFFFF);
		const uint64_t token = QRandomGenerator::global()->generate64();
		const QByteArray pkt = packPacket(PKT_PING, m_seq, token);

		const QString key = QStringLiteral("%1:%2").arg(m_seq).arg(token);
		m_inflight.insert(key, {peer.id, nowNs});
		peer.sentCount++;

		if(peer.sentCount >= 3 && (peer.lastPongMs == 0 || (nowMs - peer.lastPongMs) > UNREACHABLE_AFTER_MS))
		{
			if(peer.status != QStringLiteral("unreachable"))
			{
				peer.status = QStringLiteral("unreachable");
				peer.hasRtt = false;
				peer.rttMs = 0;
				peer.rttP75Ms = 0;
				peer.samples.clear();
				changed = true;
			}
		}

		for(const auto& dst : peerDestinations(peer))
		{
			m_socket->writeDatagram(pkt, dst.first, dst.second);
		}
	}

	if(changed)
	{
		emitUpdateIfChanged(false);
	}
}

void LobbyP2PProber::onReadyRead()
{
	if(!m_socket) return;

	bool anyPong = false;
	while(m_socket->hasPendingDatagrams())
	{
		QByteArray dgram;
		dgram.resize(static_cast<int>(m_socket->pendingDatagramSize()));
		QHostAddress sender;
		quint16 senderPort = 0;
		const qint64 readLen = m_socket->readDatagram(dgram.data(), dgram.size(), &sender, &senderPort);
		if(readLen < PKT_SIZE) continue;
		if(dgram[0] != 'G' || dgram[1] != 'S' || dgram[2] != 'D' || dgram[3] != 'P') continue;

		const uint8_t pktType = static_cast<uint8_t>(dgram[4]);
		const uint8_t ver = static_cast<uint8_t>(dgram[5]);
		if(ver != PKT_VERSION) continue;

		const uint16_t seqNum = static_cast<uint16_t>(static_cast<uint8_t>(dgram[6]) | (static_cast<uint8_t>(dgram[7]) << 8));
		uint64_t token = 0;
		for(int i = 0; i < 8; ++i)
		{
			token |= static_cast<uint64_t>(static_cast<uint8_t>(dgram[8 + i])) << (i * 8);
		}

		if(pktType == PKT_PING)
		{
			const QByteArray pong = packPacket(PKT_PONG, seqNum, token);
			m_socket->writeDatagram(pong, sender, senderPort);
		}
		else if(pktType == PKT_PONG)
		{
			const QString key = QStringLiteral("%1:%2").arg(seqNum).arg(token);
			auto infIt = m_inflight.find(key);
			if(infIt == m_inflight.end()) continue;

			const qint64 nowNs = m_clock.nsecsElapsed();
			const double rttMs = static_cast<double>(nowNs - infIt->sentAtNs) / 1000000.0;
			const QString peerId = infIt->peerId;
			m_inflight.erase(infIt);

			auto peerIt = m_peers.find(peerId);
			if(peerIt == m_peers.end()) continue;

			PeerState& peer = peerIt.value();
			peer.lastPongMs = nowNs / 1000000;
			peer.status = QStringLiteral("ok");
			peer.samples.push_back(rttMs);
			while(peer.samples.size() > SAMPLE_WINDOW)
			{
				peer.samples.pop_front();
			}

			QVector<double> sorted(peer.samples.begin(), peer.samples.end());
			std::sort(sorted.begin(), sorted.end());
			const int n = sorted.size();
			const double med = (n % 2 == 1) ? sorted[n / 2] : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2]);
			const int p75Idx = qMin(n - 1, static_cast<int>(std::floor(0.75 * n)));
			peer.hasRtt = true;
			peer.rttMs = qMax(0, static_cast<int>(std::llround(med)));
			peer.rttP75Ms = qMax(0, static_cast<int>(std::llround(sorted[p75Idx])));
			anyPong = true;
		}
	}

	if(anyPong)
	{
		emitUpdateIfChanged(false);
	}
}

void LobbyP2PProber::emitUpdateIfChanged(bool force)
{
	if(m_roomId.isEmpty()) return;

	bool changed = force || (m_peers.size() != m_lastReported.size());
	QJsonObject bySlot;
	QJsonObject reportById;
	QMap<QString, ReportedSummary> nextReported;

	for(auto it = m_peers.constBegin(); it != m_peers.constEnd(); ++it)
	{
		const PeerState& peer = it.value();
		ReportedSummary cur{peer.status, peer.hasRtt, peer.rttMs};
		nextReported.insert(peer.id, cur);

		auto prevIt = m_lastReported.find(peer.id);
		if(prevIt == m_lastReported.end() ||
		   prevIt->status != cur.status ||
		   prevIt->hasRtt != cur.hasRtt ||
		   prevIt->rttMs != cur.rttMs)
		{
			changed = true;
		}

		QJsonObject slotObj;
		slotObj.insert(QStringLiteral("status"), peer.status);
		slotObj.insert(QStringLiteral("rttMs"), peer.hasRtt ? QJsonValue(peer.rttMs) : QJsonValue::Null);
		slotObj.insert(QStringLiteral("rttP75Ms"), peer.hasRtt ? QJsonValue(peer.rttP75Ms) : QJsonValue::Null);
		bySlot.insert(QString::number(peer.slot), slotObj);

		QJsonObject repObj;
		repObj.insert(QStringLiteral("status"), peer.status);
		repObj.insert(QStringLiteral("rttMs"), peer.hasRtt ? QJsonValue(peer.rttMs) : QJsonValue::Null);
		reportById.insert(peer.id, repObj);
	}

	if(!changed) return;
	m_lastReported = nextReported;
	emit probeUpdated(m_roomId, bySlot, reportById);
}
