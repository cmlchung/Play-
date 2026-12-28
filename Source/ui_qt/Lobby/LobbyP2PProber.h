#pragma once

#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QVector>
#include <deque>

class QTimer;
class QUdpSocket;

/**
 * Direct UDP peer prober active while in a Direct P2P room (closed before Play! launches).
 * Wire-compatible with gsd-lobby-client's P2PProber and Android LobbyP2PProber (<4sBBHQ, magic "GSDP").
 */
class LobbyP2PProber : public QObject
{
	Q_OBJECT

public:
	struct HostPort
	{
		QString host;
		int port = 0; // 0 = unspecified
	};

	explicit LobbyP2PProber(QObject* parent = nullptr);
	~LobbyP2PProber() override;

	static HostPort parseTargetHostPort(const QString& entry);
	static bool isValidIpOrIpPort(const QString& entry);

	void startOrUpdate(const QString& roomId, int selfSlot, const QString& selfTarget, const QJsonArray& peersArr);
	void stop();

signals:
	void probeUpdated(const QString& roomId, const QJsonObject& bySlot, const QJsonObject& reportById);

private:
	struct PeerState
	{
		QString id;
		int slot = 0;
		QString host;
		int port = 0;
		std::deque<double> samples;
		bool hasRtt = false;
		int rttMs = 0;
		int rttP75Ms = 0;
		int sentCount = 0;
		qint64 lastPongMs = 0;
		QString status = QStringLiteral("probing");
	};

	struct InflightEntry
	{
		QString peerId;
		qint64 sentAtNs = 0;
	};

	struct ReportedSummary
	{
		QString status;
		bool hasRtt = false;
		int rttMs = 0;
	};

	bool bindSocket(int preferredPort);
	void onReadyRead();
	void sendPings();
	void emitUpdateIfChanged(bool force);
	QVector<QPair<QHostAddress, quint16>> peerDestinations(const PeerState& peer) const;
	static QByteArray packPacket(uint8_t pktType, uint16_t seqNum, uint64_t token);

	QUdpSocket* m_socket = nullptr;
	QTimer* m_probeTimer = nullptr;
	QElapsedTimer m_clock;

	quint16 m_localPort = 0;
	QString m_roomId;
	int m_selfSlot = 1;
	uint16_t m_seq = 0;

	QMap<QString, PeerState> m_peers;
	QMap<QString, InflightEntry> m_inflight;
	QMap<QString, ReportedSummary> m_lastReported;
};
