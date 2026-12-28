#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QNetworkAccessManager;
class QUdpSocket;
class LobbyP2PProber;
class LobbySocketClient;

class LobbyWidget : public QWidget
{
	Q_OBJECT

public:
	explicit LobbyWidget(QWidget* parent = nullptr);
	~LobbyWidget() override;

	static void RegisterPreferences();
	void disconnectLobby();
	void refreshRomStatus();

signals:
	void launchArcadeRequested(const QString& gameId);
	void backToGamesRequested();
	void openSettingsRequested();
	void openControllerConfigRequested();

private slots:
	void onConnectClicked();
	void onPickRomsFolderClicked();
	void onGameChanged();
	void onRoomSelectionChanged();
	void onJoinCreateClicked();
	void onLeaveClicked();
	void onReadyClicked();
	void onRoomSettingsChanged();

	void onSocketConnected();
	void onSocketConnectError(const QString& message, bool isServerRejection);
	void onSocketDisconnected(const QString& reason);
	void onSocketReconnecting(int attempt, int maxAttempts);
	void onSocketEvent(const QString& eventName, const QJsonValue& payload);
	void onP2PProbeUpdated(const QString& roomId, const QJsonObject& bySlot, const QJsonObject& reportById);

private:
	void buildUi();
	void applyStyleSheet();
	void loadSavedPrefs();
	void savePrefs();

	void setConnectionState(const QString& state, const QString& statusText = QString());
	void updateControlsState();
	void renderRooms(bool checkLeftRoom);
	void renderActiveRoom(const QJsonObject* activeRoom);
	void handleLeftRoom();
	void handleLaunchGame(const QJsonObject& data);
	void handleQueueAssign(const QJsonObject& data);
	void ensureQueueCtrlSocket();
	void stopQueueCtrlSocket();
	bool sendQueueCtrlCmd(const QString& cmd);
	void onQueueCtrlReadyRead();
	void handleQueueCtrlEvent(const QString& ev);
	void uploadQueueSnapshot(const QString& localPath, const QMap<QString, QString>& kv);
	void downloadAndSpectateSnapshot(const QJsonObject& data);
	void updateRoomModeControls();

	const QJsonObject* findRoomById(const QString& roomId) const;
	bool isSoloHostInCurrentRoom() const;
	static QString sanitizeDelaySteps(const QJsonValue& raw);

	LobbySocketClient* m_socket = nullptr;
	LobbyP2PProber* m_p2pProber = nullptr;

	// Header widgets
	QLabel* m_playVersionBadge = nullptr;
	QPushButton* m_backToGamesBtn = nullptr;
	QPushButton* m_settingsBtn = nullptr;
	QPushButton* m_controllerBtn = nullptr;

	// Player card widgets
	QLineEdit* m_nameInput = nullptr;
	QLineEdit* m_ipInput = nullptr;
	QComboBox* m_gameSelect = nullptr;
	QLabel* m_romHashLabel = nullptr;
	QPushButton* m_romsFolderBtn = nullptr;
	QLabel* m_warningBanner = nullptr;
	QPushButton* m_connectBtn = nullptr;

	// Rooms card widgets
	QLabel* m_roomsTitleLabel = nullptr;
	QLabel* m_roomCountBadge = nullptr;
	QListWidget* m_roomsList = nullptr;
	QLineEdit* m_roomInput = nullptr;
	QComboBox* m_roomModeSelect = nullptr;
	QLabel* m_playersLbl = nullptr;
	QComboBox* m_maxPlayersSelect = nullptr;
	QComboBox* m_damageSelect = nullptr;
	QComboBox* m_timerSelect = nullptr;
	QCheckBox* m_relayCheckbox = nullptr;
	QPushButton* m_joinBtn = nullptr;
	QPushButton* m_leaveBtn = nullptr;

	// Active room widgets
	QFrame* m_activeRoomFrame = nullptr;
	QLabel* m_activeRoomHeader = nullptr;
	QListWidget* m_playersList = nullptr;
	QPushButton* m_readyBtn = nullptr;

	// Bottom status bar
	QLabel* m_statusDot = nullptr;
	QLabel* m_statusText = nullptr;
	QLabel* m_onlineCountLabel = nullptr;
	QLabel* m_versionLabel = nullptr;

	// State
	bool m_serverConfigured = false;
	bool m_updatingControls = false;
	QString m_connectionState = QStringLiteral("disconnected"); // disconnected | connecting | connected
	QString m_connectedGame;
	QString m_romHash;
	QString m_currentRoomId;
	bool m_currentRoomUseRelay = true;
	int m_selfSlot = 0;
	int m_selfMemberId = 0;
	bool m_selfReady = false;
	bool m_relayEnabledOnServer = true;
	bool m_lastModeIsQueue = false;

	QVector<QJsonObject> m_rooms;
	QJsonObject m_p2pBySlot;

	// Arcade Queue localhost UDP control bridge <-> CPS2VM::m_lobbyControl
	QUdpSocket* m_queueCtrlSocket = nullptr;
	QNetworkAccessManager* m_snapNam = nullptr;
	quint16 m_queueCtrlPort = 0;
	QString m_queueCtrlToken;
	quint16 m_queueCtrlPeerPort = 0;
	QString m_queueCurrentMode;
	int m_queueCurrentSlot = 1;
	QString m_queueCurrentGame;
	quint32 m_queueSenderId = 0;
	bool m_queueSnapArmed = false;
	QString m_queueSnapUploadPath;
	QString m_queueSnapSocketId;
	QString m_pendingSpectateCmd;
	QJsonObject m_lastQueueAssign;
};
