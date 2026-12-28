#include "LobbySocketClient.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>

static constexpr int MAX_RECONNECT_ATTEMPTS = 3;
static constexpr int INITIAL_RECONNECT_DELAY_MS = 1500;
static constexpr int MAX_RECONNECT_DELAY_MS = 5000;
static constexpr int HTTP_TIMEOUT_MS = 35000;

LobbySocketClient::LobbySocketClient(QObject* parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
    , m_watchdogTimer(new QTimer(this))
    , m_reconnectTimer(new QTimer(this))
{
	m_watchdogTimer->setSingleShot(true);
	connect(m_watchdogTimer, &QTimer::timeout, this, [this]() {
		if(m_wantConnection)
		{
			scheduleReconnect(QStringLiteral("Ping timeout"));
		}
	});

	m_reconnectTimer->setSingleShot(true);
	connect(m_reconnectTimer, &QTimer::timeout, this, [this]() {
		if(m_wantConnection)
		{
			startAttempt();
		}
	});
}

LobbySocketClient::~LobbySocketClient()
{
	disconnectFromServer();
}

void LobbySocketClient::connectToServer(const QString& serverUrl, const QJsonObject& authPayload)
{
	cleanupTransport();
	m_reconnectTimer->stop();

	m_baseUrl = QUrl(serverUrl.trimmed());
	m_authPayload = authPayload;
	m_wantConnection = true;
	m_hasConnectedOnce = false;
	m_reconnectAttempt = 0;

	if(!m_baseUrl.isValid() || (m_baseUrl.scheme() != "https" && m_baseUrl.scheme() != "http"))
	{
		m_wantConnection = false;
		emit connectError(QStringLiteral("Invalid lobby server URL."), true);
		return;
	}

	startAttempt();
}

void LobbySocketClient::disconnectFromServer()
{
	const bool wasConnected = m_sioConnected;
	m_wantConnection = false;
	m_reconnectTimer->stop();
	if(m_wsUpgraded && m_wsSocket)
	{
		sendEioPacket(QStringLiteral("41"));
		sendEioPacket(QStringLiteral("1"));
	}
	cleanupTransport();
	if(wasConnected)
	{
		emit disconnected(QStringLiteral("client disconnect"));
	}
}

void LobbySocketClient::emitEvent(const QString& eventName, const QJsonValue& payload)
{
	if(!m_sioConnected) return;
	QJsonArray arr;
	arr.append(eventName);
	if(!payload.isUndefined())
	{
		arr.append(payload);
	}
	const QByteArray json = QJsonDocument(arr).toJson(QJsonDocument::Compact);
	sendEioPacket(QStringLiteral("42") + QString::fromUtf8(json));
}

void LobbySocketClient::cleanupTransport()
{
	++m_sessionGen;
	m_watchdogTimer->stop();
	m_sioConnected = false;
	m_sid.clear();
	m_sioSid.clear();
	m_canUpgradeWs = false;
	m_outQueue.clear();

	if(m_pollGetReply)
	{
		m_pollGetReply->disconnect(this);
		m_pollGetReply->abort();
		m_pollGetReply->deleteLater();
		m_pollGetReply = nullptr;
	}
	if(m_pollPostReply)
	{
		m_pollPostReply->disconnect(this);
		m_pollPostReply->abort();
		m_pollPostReply->deleteLater();
		m_pollPostReply = nullptr;
	}
	closeWebSocket();
}

void LobbySocketClient::closeWebSocket()
{
	m_wsHandshakeDone = false;
	m_wsUpgraded = false;
	m_wsReadBuf.clear();
	m_wsExpectedAccept.clear();
	m_wsFragBuf.clear();
	m_wsFragOpcode = 0;
	if(m_wsSocket)
	{
		m_wsSocket->disconnect(this);
		m_wsSocket->abort();
		m_wsSocket->deleteLater();
		m_wsSocket = nullptr;
	}
}

void LobbySocketClient::startAttempt()
{
	cleanupTransport();
	startPollingOpen();
}

void LobbySocketClient::scheduleReconnect(const QString& reason)
{
	const bool wasConnected = m_sioConnected;
	cleanupTransport();

	if(!m_wantConnection) return;

	if(wasConnected)
	{
		emit disconnected(reason);
	}

	if(m_reconnectAttempt >= MAX_RECONNECT_ATTEMPTS)
	{
		m_wantConnection = false;
		if(m_hasConnectedOnce)
		{
			emit disconnected(reason);
		}
		else
		{
			emit connectError(reason, false);
		}
		return;
	}

	++m_reconnectAttempt;
	const int delay = qMin(INITIAL_RECONNECT_DELAY_MS * m_reconnectAttempt, MAX_RECONNECT_DELAY_MS);
	emit reconnecting(m_reconnectAttempt, MAX_RECONNECT_ATTEMPTS);
	m_reconnectTimer->start(delay);
}

QUrl LobbySocketClient::buildEndpointUrl(const QString& transport, bool includeSid) const
{
	QUrl url = m_baseUrl;
	QString path = url.path();
	if(path.endsWith('/')) path.chop(1);
	path += QStringLiteral("/socket.io/");
	url.setPath(path);

	QUrlQuery q;
	q.addQueryItem(QStringLiteral("EIO"), QStringLiteral("4"));
	q.addQueryItem(QStringLiteral("transport"), transport);
	if(includeSid && !m_sid.isEmpty())
	{
		q.addQueryItem(QStringLiteral("sid"), m_sid);
	}
	if(transport == QStringLiteral("polling"))
	{
		q.addQueryItem(QStringLiteral("t"), QString::number(QDateTime::currentMSecsSinceEpoch(), 36));
	}
	url.setQuery(q);
	return url;
}

void LobbySocketClient::startPollingOpen()
{
	QNetworkRequest req(buildEndpointUrl(QStringLiteral("polling"), false));
	req.setTransferTimeout(10000);
	const uint64_t gen = m_sessionGen;
	m_pollGetReply = m_nam->get(req);
	connect(m_pollGetReply, &QNetworkReply::finished, this, [this, gen, reply = m_pollGetReply]() {
		if(gen != m_sessionGen)
		{
			reply->deleteLater();
			return;
		}
		m_pollGetReply = nullptr;
		handlePollingOpenFinished(reply);
	});
}

void LobbySocketClient::handlePollingOpenFinished(QNetworkReply* reply)
{
	const auto err = reply->error();
	const QString errStr = reply->errorString();
	const QByteArray body = reply->readAll();
	reply->deleteLater();

	if(!m_wantConnection) return;

	if(err != QNetworkReply::NoError || body.isEmpty() || body[0] != '0')
	{
		scheduleReconnect(err != QNetworkReply::NoError ? errStr : QStringLiteral("Invalid handshake response"));
		return;
	}

	const int sep = body.indexOf('\x1e');
	const QByteArray openJson = (sep >= 0) ? body.mid(1, sep - 1) : body.mid(1);
	const QJsonDocument doc = QJsonDocument::fromJson(openJson);
	if(!doc.isObject())
	{
		scheduleReconnect(QStringLiteral("Malformed Engine.IO handshake"));
		return;
	}

	const QJsonObject obj = doc.object();
	m_sid = obj.value(QStringLiteral("sid")).toString();
	if(m_sid.isEmpty())
	{
		scheduleReconnect(QStringLiteral("Missing session ID"));
		return;
	}
	m_pingIntervalMs = obj.value(QStringLiteral("pingInterval")).toInt(25000);
	m_pingTimeoutMs = obj.value(QStringLiteral("pingTimeout")).toInt(20000);
	const QJsonArray upgrades = obj.value(QStringLiteral("upgrades")).toArray();
	m_canUpgradeWs = upgrades.contains(QStringLiteral("websocket"));

	resetPingWatchdog();

	// Send Socket.IO namespace connect packet with auth payload.
	const QByteArray authJson = QJsonDocument(m_authPayload).toJson(QJsonDocument::Compact);
	sendEioPacket(QStringLiteral("40") + QString::fromUtf8(authJson));

	// Start long-poll GET to receive the Socket.IO 40/44 response and events.
	startPollingGet();

	if(sep >= 0 && sep + 1 < body.size())
	{
		handleEioPayload(body.mid(sep + 1));
	}
}

void LobbySocketClient::startPollingGet()
{
	if(!m_wantConnection || m_wsUpgraded || m_sid.isEmpty() || m_pollGetReply) return;

	QNetworkRequest req(buildEndpointUrl(QStringLiteral("polling"), true));
	req.setTransferTimeout(m_pingIntervalMs + m_pingTimeoutMs + 10000);
	const uint64_t gen = m_sessionGen;
	m_pollGetReply = m_nam->get(req);
	connect(m_pollGetReply, &QNetworkReply::finished, this, [this, gen, reply = m_pollGetReply]() {
		if(gen != m_sessionGen)
		{
			reply->deleteLater();
			return;
		}
		m_pollGetReply = nullptr;
		handlePollingGetFinished(reply);
	});
}

void LobbySocketClient::handlePollingGetFinished(QNetworkReply* reply)
{
	const auto err = reply->error();
	const QString errStr = reply->errorString();
	const QByteArray body = reply->readAll();
	reply->deleteLater();

	if(!m_wantConnection) return;

	if(m_wsUpgraded)
	{
		// Final poll flushed on upgrade (usually "6" noop); deliver any piggybacked packets then stop polling.
		if(err == QNetworkReply::NoError && !body.isEmpty())
		{
			handleEioPayload(body);
		}
		return;
	}

	if(err != QNetworkReply::NoError)
	{
		scheduleReconnect(errStr);
		return;
	}

	if(!body.isEmpty())
	{
		handleEioPayload(body);
	}

	if(m_wantConnection && !m_wsUpgraded && !m_sid.isEmpty())
	{
		startPollingGet();
	}
}

void LobbySocketClient::sendEioPacket(const QString& packet)
{
	if(m_wsUpgraded && m_wsSocket)
	{
		sendWsFrame(0x1, packet.toUtf8());
		return;
	}
	m_outQueue.append(packet);
	flushPollingPostQueue();
}

void LobbySocketClient::flushPollingPostQueue()
{
	if(!m_wantConnection || m_wsUpgraded || m_sid.isEmpty() || m_pollPostReply || m_outQueue.isEmpty()) return;

	const QString joined = m_outQueue.join(QChar(0x1E));
	m_outQueue.clear();

	QNetworkRequest req(buildEndpointUrl(QStringLiteral("polling"), true));
	req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/plain; charset=UTF-8"));
	req.setTransferTimeout(HTTP_TIMEOUT_MS);

	const uint64_t gen = m_sessionGen;
	m_pollPostReply = m_nam->post(req, joined.toUtf8());
	connect(m_pollPostReply, &QNetworkReply::finished, this, [this, gen, reply = m_pollPostReply]() {
		if(gen != m_sessionGen)
		{
			reply->deleteLater();
			return;
		}
		m_pollPostReply = nullptr;
		handlePollingPostFinished(reply);
	});
}

void LobbySocketClient::handlePollingPostFinished(QNetworkReply* reply)
{
	const auto err = reply->error();
	const QString errStr = reply->errorString();
	reply->deleteLater();

	if(!m_wantConnection) return;

	if(err != QNetworkReply::NoError)
	{
		if(!m_wsUpgraded)
		{
			scheduleReconnect(errStr);
		}
		return;
	}

	if(!m_wsUpgraded && !m_outQueue.isEmpty())
	{
		flushPollingPostQueue();
	}
}

void LobbySocketClient::startWebSocketUpgrade()
{
	if(!m_wantConnection || !m_canUpgradeWs || m_wsSocket || m_sid.isEmpty()) return;

	const bool useTls = (m_baseUrl.scheme() == QStringLiteral("https"));
	if(useTls)
	{
		auto* sslSock = new QSslSocket(this);
		m_wsSocket = sslSock;
		connect(sslSock, &QSslSocket::encrypted, this, &LobbySocketClient::onWsTransportConnected);
		connect(sslSock, &QSslSocket::sslErrors, this, [this](const QList<QSslError>&) {
			onWsError();
		});
	}
	else
	{
		m_wsSocket = new QTcpSocket(this);
		connect(m_wsSocket, &QTcpSocket::connected, this, &LobbySocketClient::onWsTransportConnected);
	}

	connect(m_wsSocket, &QTcpSocket::readyRead, this, &LobbySocketClient::onWsReadyRead);
	connect(m_wsSocket, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
		onWsError();
	});
	connect(m_wsSocket, &QAbstractSocket::disconnected, this, &LobbySocketClient::onWsDisconnected);

	const int port = m_baseUrl.port(useTls ? 443 : 80);
	if(useTls)
	{
		static_cast<QSslSocket*>(m_wsSocket)->connectToHostEncrypted(m_baseUrl.host(), static_cast<quint16>(port));
	}
	else
	{
		m_wsSocket->connectToHost(m_baseUrl.host(), static_cast<quint16>(port));
	}
}

void LobbySocketClient::onWsTransportConnected()
{
	if(!m_wsSocket || !m_wantConnection || m_sid.isEmpty()) return;

	QByteArray randBytes(16, Qt::Uninitialized);
	for(int i = 0; i < 16; ++i)
	{
		randBytes[i] = static_cast<char>(QRandomGenerator::global()->bounded(256));
	}
	const QByteArray wsKey = randBytes.toBase64();
	const QByteArray acceptSrc = wsKey + QByteArrayLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
	m_wsExpectedAccept = QCryptographicHash::hash(acceptSrc, QCryptographicHash::Sha1).toBase64();

	const QUrl wsUrl = buildEndpointUrl(QStringLiteral("websocket"), true);
	QString pathAndQuery = wsUrl.path(QUrl::FullyEncoded);
	if(wsUrl.hasQuery())
	{
		pathAndQuery += '?' + wsUrl.query(QUrl::FullyEncoded);
	}

	const bool useTls = (m_baseUrl.scheme() == QStringLiteral("https"));
	const int defaultPort = useTls ? 443 : 80;
	const int port = m_baseUrl.port(defaultPort);
	const QString hostHeader = (port == defaultPort)
	                               ? m_baseUrl.host()
	                               : QStringLiteral("%1:%2").arg(m_baseUrl.host()).arg(port);

	QByteArray req;
	req += "GET " + pathAndQuery.toUtf8() + " HTTP/1.1\r\n";
	req += "Host: " + hostHeader.toUtf8() + "\r\n";
	req += "Upgrade: websocket\r\n";
	req += "Connection: Upgrade\r\n";
	req += "Sec-WebSocket-Key: " + wsKey + "\r\n";
	req += "Sec-WebSocket-Version: 13\r\n\r\n";
	m_wsSocket->write(req);
}

void LobbySocketClient::onWsReadyRead()
{
	if(!m_wsSocket) return;
	m_wsReadBuf.append(m_wsSocket->readAll());

	if(!m_wsHandshakeDone)
	{
		const int hdrEnd = m_wsReadBuf.indexOf("\r\n\r\n");
		if(hdrEnd < 0)
		{
			if(m_wsReadBuf.size() > 16384)
			{
				onWsError();
			}
			return;
		}
		const QByteArray headerBlock = m_wsReadBuf.left(hdrEnd);
		m_wsReadBuf.remove(0, hdrEnd + 4);

		const QList<QByteArray> lines = headerBlock.split('\n');
		if(lines.isEmpty() || !lines[0].contains(" 101 "))
		{
			onWsError();
			return;
		}
		QByteArray acceptHeader;
		for(int i = 1; i < lines.size(); ++i)
		{
			const QByteArray line = lines[i].trimmed();
			const int colon = line.indexOf(':');
			if(colon > 0)
			{
				if(line.left(colon).trimmed().toLower() == "sec-websocket-accept")
				{
					acceptHeader = line.mid(colon + 1).trimmed();
					break;
				}
			}
		}
		if(acceptHeader != m_wsExpectedAccept)
		{
			onWsError();
			return;
		}

		m_wsHandshakeDone = true;
		// Send Engine.IO v4 WebSocket upgrade probe.
		sendWsFrame(0x1, QByteArrayLiteral("2probe"));
	}

	processWsFrames();
}

void LobbySocketClient::processWsFrames()
{
	while(m_wsSocket && m_wsHandshakeDone)
	{
		if(m_wsReadBuf.size() < 2) return;

		const uint8_t b0 = static_cast<uint8_t>(m_wsReadBuf[0]);
		const uint8_t b1 = static_cast<uint8_t>(m_wsReadBuf[1]);
		const bool fin = (b0 & 0x80) != 0;
		const uint8_t opcode = b0 & 0x0F;
		const bool masked = (b1 & 0x80) != 0;
		uint64_t payloadLen = b1 & 0x7F;
		int offset = 2;

		if(payloadLen == 126)
		{
			if(m_wsReadBuf.size() < offset + 2) return;
			payloadLen = (static_cast<uint64_t>(static_cast<uint8_t>(m_wsReadBuf[offset])) << 8) |
			             static_cast<uint64_t>(static_cast<uint8_t>(m_wsReadBuf[offset + 1]));
			offset += 2;
		}
		else if(payloadLen == 127)
		{
			if(m_wsReadBuf.size() < offset + 8) return;
			payloadLen = 0;
			for(int i = 0; i < 8; ++i)
			{
				payloadLen = (payloadLen << 8) | static_cast<uint8_t>(m_wsReadBuf[offset + i]);
			}
			offset += 8;
		}

		if(payloadLen > 4 * 1024 * 1024)
		{
			onWsError();
			return;
		}

		QByteArray maskKey;
		if(masked)
		{
			if(m_wsReadBuf.size() < offset + 4) return;
			maskKey = m_wsReadBuf.mid(offset, 4);
			offset += 4;
		}

		if(static_cast<uint64_t>(m_wsReadBuf.size() - offset) < payloadLen) return;

		QByteArray payload = m_wsReadBuf.mid(offset, static_cast<int>(payloadLen));
		m_wsReadBuf.remove(0, offset + static_cast<int>(payloadLen));

		if(masked)
		{
			for(int i = 0; i < payload.size(); ++i)
			{
				payload[i] = static_cast<char>(payload[i] ^ maskKey[i & 3]);
			}
		}

		if(opcode == 0x8) // Close
		{
			onWsDisconnected();
			return;
		}
		else if(opcode == 0x9) // Ping
		{
			sendWsFrame(0xA, payload);
			continue;
		}
		else if(opcode == 0xA) // Pong
		{
			continue;
		}

		QByteArray message;
		uint8_t effectiveOpcode = opcode;
		if(!fin)
		{
			if(opcode != 0x0)
			{
				m_wsFragOpcode = opcode;
				m_wsFragBuf = payload;
			}
			else
			{
				m_wsFragBuf.append(payload);
			}
			continue;
		}
		else if(opcode == 0x0)
		{
			m_wsFragBuf.append(payload);
			message = m_wsFragBuf;
			effectiveOpcode = m_wsFragOpcode;
			m_wsFragBuf.clear();
			m_wsFragOpcode = 0;
		}
		else
		{
			message = payload;
		}

		if(effectiveOpcode == 0x1) // Text frame
		{
			const QString pkt = QString::fromUtf8(message);
			if(!m_wsUpgraded && pkt == QStringLiteral("3probe"))
			{
				m_wsUpgraded = true;
				sendWsFrame(0x1, QByteArrayLiteral("5")); // Engine.IO upgrade complete
				// Flush any queued packets over WebSocket.
				if(!m_outQueue.isEmpty())
				{
					const QStringList pending = m_outQueue;
					m_outQueue.clear();
					for(const QString& p : pending)
					{
						sendWsFrame(0x1, p.toUtf8());
					}
				}
			}
			else
			{
				handleEioPacket(pkt);
			}
		}
	}
}

void LobbySocketClient::sendWsFrame(uint8_t opcode, const QByteArray& payload)
{
	if(!m_wsSocket || !m_wsHandshakeDone) return;

	QByteArray frame;
	frame.reserve(payload.size() + 14);
	frame.append(static_cast<char>(0x80 | (opcode & 0x0F)));

	const uint64_t len = static_cast<uint64_t>(payload.size());
	if(len < 126)
	{
		frame.append(static_cast<char>(0x80 | len));
	}
	else if(len <= 0xFFFF)
	{
		frame.append(static_cast<char>(0x80 | 126));
		frame.append(static_cast<char>((len >> 8) & 0xFF));
		frame.append(static_cast<char>(len & 0xFF));
	}
	else
	{
		frame.append(static_cast<char>(0x80 | 127));
		for(int i = 7; i >= 0; --i)
		{
			frame.append(static_cast<char>((len >> (i * 8)) & 0xFF));
		}
	}

	uint8_t mask[4];
	for(int i = 0; i < 4; ++i)
	{
		mask[i] = static_cast<uint8_t>(QRandomGenerator::global()->bounded(256));
		frame.append(static_cast<char>(mask[i]));
	}

	for(int i = 0; i < payload.size(); ++i)
	{
		frame.append(static_cast<char>(static_cast<uint8_t>(payload[i]) ^ mask[i & 3]));
	}

	m_wsSocket->write(frame);
}

void LobbySocketClient::onWsError()
{
	const bool wasUpgraded = m_wsUpgraded;
	const QString errStr = m_wsSocket ? m_wsSocket->errorString() : QStringLiteral("WebSocket error");
	closeWebSocket();

	if(!m_wantConnection) return;

	if(wasUpgraded)
	{
		scheduleReconnect(errStr);
	}
	// If WS failed before upgrade completed, polling stays active transparently!
}

void LobbySocketClient::onWsDisconnected()
{
	const bool wasUpgraded = m_wsUpgraded;
	closeWebSocket();

	if(!m_wantConnection) return;

	if(wasUpgraded)
	{
		scheduleReconnect(QStringLiteral("WebSocket closed"));
	}
}

void LobbySocketClient::handleEioPayload(const QByteArray& data)
{
	const QList<QByteArray> parts = data.split('\x1e');
	for(const QByteArray& part : parts)
	{
		if(!part.isEmpty())
		{
			handleEioPacket(QString::fromUtf8(part));
		}
	}
}

void LobbySocketClient::handleEioPacket(const QString& packet)
{
	if(packet.isEmpty()) return;

	resetPingWatchdog();
	const QChar type = packet[0];
	if(type == '2') // Engine.IO ping
	{
		sendEioPacket(QStringLiteral("3")); // pong
	}
	else if(type == '3') // Engine.IO pong
	{
	}
	else if(type == '6') // Engine.IO noop
	{
	}
	else if(type == '1') // Engine.IO close
	{
		scheduleReconnect(QStringLiteral("Server closed connection"));
	}
	else if(type == '4') // Engine.IO message -> Socket.IO packet
	{
		handleSioPacket(packet.mid(1));
	}
}

void LobbySocketClient::handleSioPacket(const QString& sioData)
{
	if(sioData.isEmpty()) return;
	const QChar sioType = sioData[0];

	if(sioType == '0') // Socket.IO CONNECT
	{
		if(sioData.size() > 1)
		{
			const QJsonDocument doc = QJsonDocument::fromJson(sioData.mid(1).toUtf8());
			if(doc.isObject())
			{
				const QString parsedSid = doc.object().value(QStringLiteral("sid")).toString();
				if(!parsedSid.isEmpty()) m_sioSid = parsedSid;
			}
		}
		if(!m_sioConnected)
		{
			m_sioConnected = true;
			m_hasConnectedOnce = true;
			m_reconnectAttempt = 0;
			emit connected();
			if(m_canUpgradeWs && !m_wsSocket)
			{
				startWebSocketUpgrade();
			}
		}
	}
	else if(sioType == '1') // Socket.IO DISCONNECT
	{
		scheduleReconnect(QStringLiteral("Disconnected by server"));
	}
	else if(sioType == '4') // Socket.IO CONNECT_ERROR (server auth/version rejection)
	{
		QString msg = QStringLiteral("Connection rejected by server.");
		const QJsonDocument doc = QJsonDocument::fromJson(sioData.mid(1).toUtf8());
		if(doc.isObject())
		{
			const QString m = doc.object().value(QStringLiteral("message")).toString();
			if(!m.isEmpty()) msg = m;
		}
		m_wantConnection = false;
		cleanupTransport();
		emit connectError(msg, true);
	}
	else if(sioType == '2') // Socket.IO EVENT: 2[<ackId>][eventName, payload...]
	{
		const int bracket = sioData.indexOf('[');
		if(bracket < 1) return;

		const QString ackId = sioData.mid(1, bracket - 1);
		const QJsonDocument doc = QJsonDocument::fromJson(sioData.mid(bracket).toUtf8());
		if(!doc.isArray()) return;

		const QJsonArray arr = doc.array();
		if(arr.isEmpty()) return;

		const QString eventName = arr[0].toString();
		const QJsonValue payload = (arr.size() > 1) ? arr[1] : QJsonValue();

		if(eventName == QStringLiteral("rtt_ping") && !ackId.isEmpty())
		{
			sendEioPacket(QStringLiteral("43") + ackId + QStringLiteral("[true]"));
			return;
		}

		emit eventReceived(eventName, payload);
	}
}

void LobbySocketClient::resetPingWatchdog()
{
	if(m_wantConnection)
	{
		m_watchdogTimer->start(m_pingIntervalMs + m_pingTimeoutMs + 5000);
	}
}
