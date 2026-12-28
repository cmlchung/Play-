#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QTcpSocket;
class QTimer;

/**
 * Lightweight Engine.IO v4 / Socket.IO v4 client built on Qt6Network.
 * Uses ["polling", "websocket"] transport: connects via HTTPS long-polling,
 * upgrades to RFC 6455 WebSocket (QSslSocket/QTcpSocket), and falls back
 * transparently to polling if WebSocket upgrade is unavailable.
 */
class LobbySocketClient : public QObject
{
	Q_OBJECT

public:
	explicit LobbySocketClient(QObject* parent = nullptr);
	~LobbySocketClient() override;

	void connectToServer(const QString& serverUrl, const QJsonObject& authPayload);
	void disconnectFromServer();
	bool isConnected() const { return m_sioConnected; }
	QString socketId() const { return m_sioSid; }

	void emitEvent(const QString& eventName, const QJsonValue& payload = QJsonValue());

signals:
	void connected();
	void connectError(const QString& message, bool isServerRejection);
	void disconnected(const QString& reason);
	void reconnecting(int attempt, int maxAttempts);
	void eventReceived(const QString& eventName, const QJsonValue& payload);

private:
	void startAttempt();
	void cleanupTransport();
	void scheduleReconnect(const QString& reason);

	// HTTP polling transport
	QUrl buildEndpointUrl(const QString& transport, bool includeSid) const;
	void startPollingOpen();
	void startPollingGet();
	void flushPollingPostQueue();
	void handlePollingOpenFinished(QNetworkReply* reply);
	void handlePollingGetFinished(QNetworkReply* reply);
	void handlePollingPostFinished(QNetworkReply* reply);

	// WebSocket upgrade (RFC 6455)
	void startWebSocketUpgrade();
	void onWsTransportConnected();
	void onWsReadyRead();
	void onWsError();
	void onWsDisconnected();
	void processWsFrames();
	void sendWsFrame(uint8_t opcode, const QByteArray& payload);
	void closeWebSocket();

	// Engine.IO / Socket.IO framing
	void sendEioPacket(const QString& packet);
	void handleEioPayload(const QByteArray& data);
	void handleEioPacket(const QString& packet);
	void handleSioPacket(const QString& sioData);
	void resetPingWatchdog();

	QNetworkAccessManager* m_nam = nullptr;
	QNetworkReply* m_pollGetReply = nullptr;
	QNetworkReply* m_pollPostReply = nullptr;

	QTcpSocket* m_wsSocket = nullptr;
	QByteArray m_wsReadBuf;
	QByteArray m_wsExpectedAccept;
	QByteArray m_wsFragBuf;
	uint8_t m_wsFragOpcode = 0;
	bool m_wsHandshakeDone = false;
	bool m_wsUpgraded = false;

	QTimer* m_watchdogTimer = nullptr;
	QTimer* m_reconnectTimer = nullptr;

	QUrl m_baseUrl;
	QJsonObject m_authPayload;
	QString m_sid;
	QString m_sioSid;
	int m_pingIntervalMs = 25000;
	int m_pingTimeoutMs = 20000;
	bool m_canUpgradeWs = false;

	QStringList m_outQueue;
	bool m_wantConnection = false;
	bool m_sioConnected = false;
	bool m_hasConnectedOnce = false;
	int m_reconnectAttempt = 0;
	uint64_t m_sessionGen = 0;
};
