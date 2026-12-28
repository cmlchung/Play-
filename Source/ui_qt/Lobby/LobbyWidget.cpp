#include "LobbyWidget.h"

#include "AppConfig.h"
#include "LobbyBuildConfig.h"
#include "LobbyP2PProber.h"
#include "LobbyRomUtils.h"
#include "LobbySocketClient.h"
#include "PS2VM_Preferences.h"
#include "PathUtils.h"
#include "QStringUtils.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStyle>
#include <QTimer>
#include <QUdpSocket>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

static constexpr const char* PREF_LOBBY_NAME = "lobby.name";
static constexpr const char* PREF_LOBBY_IP = "lobby.ip";
static constexpr const char* PREF_LOBBY_GAME = "lobby.game";
static constexpr const char* PREF_LOBBY_ROOM = "lobby.room";
static constexpr const char* PREF_LOBBY_RELAY = "lobby.relay";

LobbyWidget::LobbyWidget(QWidget* parent)
    : QWidget(parent)
    , m_socket(new LobbySocketClient(this))
    , m_p2pProber(new LobbyP2PProber(this))
{
	m_serverConfigured = (QString::fromUtf8(LOBBY_SERVER_URL).trimmed().size() > 0 &&
	                      QString::fromUtf8(LOBBY_SECRET).trimmed().size() > 0);

	buildUi();
	applyStyleSheet();
	loadSavedPrefs();
	refreshRomStatus();
	updateRoomModeControls();
	updateControlsState();

	connect(m_socket, &LobbySocketClient::connected, this, &LobbyWidget::onSocketConnected);
	connect(m_socket, &LobbySocketClient::connectError, this, &LobbyWidget::onSocketConnectError);
	connect(m_socket, &LobbySocketClient::disconnected, this, &LobbyWidget::onSocketDisconnected);
	connect(m_socket, &LobbySocketClient::reconnecting, this, &LobbyWidget::onSocketReconnecting);
	connect(m_socket, &LobbySocketClient::eventReceived, this, &LobbyWidget::onSocketEvent);
	connect(m_p2pProber, &LobbyP2PProber::probeUpdated, this, &LobbyWidget::onP2PProbeUpdated);
}

LobbyWidget::~LobbyWidget()
{
	disconnectLobby();
}

void LobbyWidget::RegisterPreferences()
{
	CAppConfig::GetInstance().RegisterPreferenceString(PREF_LOBBY_NAME, "Player");
	CAppConfig::GetInstance().RegisterPreferenceString(PREF_LOBBY_IP, "");
	CAppConfig::GetInstance().RegisterPreferenceString(PREF_LOBBY_GAME, "gundzaft2");
	CAppConfig::GetInstance().RegisterPreferenceString(PREF_LOBBY_ROOM, "Room 1");
	CAppConfig::GetInstance().RegisterPreferenceBoolean(PREF_LOBBY_RELAY, true);
}

void LobbyWidget::disconnectLobby()
{
	m_p2pProber->stop();
	stopQueueCtrlSocket();
	m_socket->disconnectFromServer();
}

void LobbyWidget::buildUi()
{
	setObjectName(QStringLiteral("LobbyRoot"));

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(0, 0, 0, 0);
	rootLayout->setSpacing(0);

	// Top action bar (handy for Steam Deck Gaming Mode / fullscreen where menu bar is hidden)
	auto* topBar = new QFrame(this);
	topBar->setObjectName(QStringLiteral("TopBar"));
	auto* topLayout = new QHBoxLayout(topBar);
	topLayout->setContentsMargins(12, 8, 12, 8);
	topLayout->setSpacing(8);

	auto* titleLabel = new QLabel(QStringLiteral("GSD LOBBY"), topBar);
	titleLabel->setObjectName(QStringLiteral("AppTitle"));
	topLayout->addWidget(titleLabel);

	m_playVersionBadge = new QLabel(QStringLiteral("Play! %1").arg(QString::fromUtf8(PLAY_VERSION)), topBar);
	m_playVersionBadge->setObjectName(QStringLiteral("BadgeMuted"));
	topLayout->addWidget(m_playVersionBadge);

	topLayout->addStretch(1);

	m_controllerBtn = new QPushButton(QStringLiteral("Controller"), topBar);
	m_controllerBtn->setObjectName(QStringLiteral("BtnGhost"));
	connect(m_controllerBtn, &QPushButton::clicked, this, &LobbyWidget::openControllerConfigRequested);
	topLayout->addWidget(m_controllerBtn);

	m_settingsBtn = new QPushButton(QStringLiteral("Settings"), topBar);
	m_settingsBtn->setObjectName(QStringLiteral("BtnGhost"));
	connect(m_settingsBtn, &QPushButton::clicked, this, &LobbyWidget::openSettingsRequested);
	topLayout->addWidget(m_settingsBtn);

	m_backToGamesBtn = new QPushButton(QStringLiteral("Games List"), topBar);
	m_backToGamesBtn->setObjectName(QStringLiteral("BtnGhost"));
	connect(m_backToGamesBtn, &QPushButton::clicked, this, &LobbyWidget::backToGamesRequested);
	topLayout->addWidget(m_backToGamesBtn);

	rootLayout->addWidget(topBar);

	// Center scrollable content container (capped width for crisp layout on wide screens & Steam Deck)
	auto* scrollArea = new QScrollArea(this);
	scrollArea->setObjectName(QStringLiteral("LobbyScroll"));
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);

	auto* scrollHost = new QWidget(scrollArea);
	scrollHost->setObjectName(QStringLiteral("LobbyScrollHost"));
	auto* outerCenter = new QHBoxLayout(scrollHost);
	outerCenter->setContentsMargins(12, 10, 12, 10);
	outerCenter->setSpacing(0);

	auto* column = new QWidget(scrollHost);
	column->setMaximumWidth(780);
	column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	auto* colLayout = new QVBoxLayout(column);
	colLayout->setContentsMargins(0, 0, 0, 0);
	colLayout->setSpacing(10);

	// --- Player Card ---
	auto* playerCard = new QFrame(column);
	playerCard->setObjectName(QStringLiteral("Card"));
	auto* playerLayout = new QVBoxLayout(playerCard);
	playerLayout->setContentsMargins(12, 10, 12, 10);
	playerLayout->setSpacing(8);

	auto* playerHeader = new QLabel(QStringLiteral("PLAYER"), playerCard);
	playerHeader->setObjectName(QStringLiteral("CardTitle"));
	playerLayout->addWidget(playerHeader);

	auto* formGrid = new QGridLayout();
	formGrid->setHorizontalSpacing(8);
	formGrid->setVerticalSpacing(6);

	auto* nameLbl = new QLabel(QStringLiteral("Name"), playerCard);
	nameLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_nameInput = new QLineEdit(playerCard);
	m_nameInput->setPlaceholderText(QStringLiteral("Player"));
	m_nameInput->setMaxLength(32);

	auto* ipLbl = new QLabel(QStringLiteral("Your IP"), playerCard);
	ipLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_ipInput = new QLineEdit(playerCard);
	m_ipInput->setPlaceholderText(QStringLiteral("blank = auto"));
	m_ipInput->setMaxLength(64);

	auto* gameLbl = new QLabel(QStringLiteral("Game"), playerCard);
	gameLbl->setObjectName(QStringLiteral("FieldLabel"));
	auto* gameRow = new QHBoxLayout();
	gameRow->setSpacing(8);
	m_gameSelect = new QComboBox(playerCard);
	m_gameSelect->addItems(LobbyRomUtils::SupportedGames());
	m_romHashLabel = new QLabel(playerCard);
	m_romHashLabel->setObjectName(QStringLiteral("BadgeMuted"));
	m_romHashLabel->hide();
	m_romsFolderBtn = new QPushButton(QStringLiteral("ROMs Folder..."), playerCard);
	m_romsFolderBtn->setObjectName(QStringLiteral("BtnGhost"));
	gameRow->addWidget(m_gameSelect, 1);
	gameRow->addWidget(m_romHashLabel);
	gameRow->addWidget(m_romsFolderBtn);

	formGrid->addWidget(nameLbl, 0, 0);
	formGrid->addWidget(m_nameInput, 0, 1);
	formGrid->addWidget(ipLbl, 1, 0);
	formGrid->addWidget(m_ipInput, 1, 1);
	formGrid->addWidget(gameLbl, 2, 0);
	formGrid->addLayout(gameRow, 2, 1);
	formGrid->setColumnMinimumWidth(0, 62);
	formGrid->setColumnStretch(1, 1);
	playerLayout->addLayout(formGrid);

	m_warningBanner = new QLabel(playerCard);
	m_warningBanner->setObjectName(QStringLiteral("WarnBanner"));
	m_warningBanner->setWordWrap(true);
	m_warningBanner->hide();
	playerLayout->addWidget(m_warningBanner);

	m_connectBtn = new QPushButton(QStringLiteral("Connect"), playerCard);
	m_connectBtn->setObjectName(QStringLiteral("BtnPrimary"));
	m_connectBtn->setMinimumHeight(34);
	playerLayout->addWidget(m_connectBtn);

	colLayout->addWidget(playerCard);

	// --- Rooms Card ---
	auto* roomsCard = new QFrame(column);
	roomsCard->setObjectName(QStringLiteral("Card"));
	auto* roomsLayout = new QVBoxLayout(roomsCard);
	roomsLayout->setContentsMargins(12, 10, 12, 10);
	roomsLayout->setSpacing(8);

	auto* roomsHdrRow = new QHBoxLayout();
	m_roomsTitleLabel = new QLabel(QStringLiteral("LOBBY ROOMS"), roomsCard);
	m_roomsTitleLabel->setObjectName(QStringLiteral("CardTitle"));
	m_roomCountBadge = new QLabel(QStringLiteral("0 rooms"), roomsCard);
	m_roomCountBadge->setObjectName(QStringLiteral("BadgeMuted"));
	m_roomCountBadge->hide();
	roomsHdrRow->addWidget(m_roomsTitleLabel);
	roomsHdrRow->addStretch(1);
	roomsHdrRow->addWidget(m_roomCountBadge);
	roomsLayout->addLayout(roomsHdrRow);

	m_roomsList = new QListWidget(roomsCard);
	m_roomsList->setObjectName(QStringLiteral("RoomsList"));
	m_roomsList->setMinimumHeight(110);
	m_roomsList->setMaximumHeight(180);
	roomsLayout->addWidget(m_roomsList);

	// Room creation / settings row
	auto* ctrlRow = new QHBoxLayout();
	ctrlRow->setSpacing(6);

	auto* roomLbl = new QLabel(QStringLiteral("Room"), roomsCard);
	roomLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_roomInput = new QLineEdit(roomsCard);
	m_roomInput->setText(QStringLiteral("Room 1"));
	m_roomInput->setMaxLength(32);

	auto* modeLbl = new QLabel(QStringLiteral("Mode"), roomsCard);
	modeLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_roomModeSelect = new QComboBox(roomsCard);
	m_roomModeSelect->addItem(QStringLiteral("Queue 2v2"), QStringLiteral("queue_4"));
	m_roomModeSelect->addItem(QStringLiteral("Queue 1v1"), QStringLiteral("queue_2"));
	m_roomModeSelect->addItem(QStringLiteral("Standard"), QStringLiteral("standard"));

	m_playersLbl = new QLabel(QStringLiteral("Players"), roomsCard);
	m_playersLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_maxPlayersSelect = new QComboBox(roomsCard);
	m_maxPlayersSelect->addItems({QStringLiteral("4"), QStringLiteral("5"), QStringLiteral("6"), QStringLiteral("7"), QStringLiteral("8")});
	m_maxPlayersSelect->setCurrentText(QStringLiteral("8"));

	auto* dmgLbl = new QLabel(QStringLiteral("Dmg"), roomsCard);
	dmgLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_damageSelect = new QComboBox(roomsCard);
	m_damageSelect->addItems({QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"), QStringLiteral("4")});
	m_damageSelect->setCurrentText(QStringLiteral("2"));

	auto* timeLbl = new QLabel(QStringLiteral("Time"), roomsCard);
	timeLbl->setObjectName(QStringLiteral("FieldLabel"));
	m_timerSelect = new QComboBox(roomsCard);
	m_timerSelect->addItems({QStringLiteral("120"), QStringLiteral("150"), QStringLiteral("180"), QStringLiteral("210")});
	m_timerSelect->setCurrentText(QStringLiteral("180"));

	ctrlRow->addWidget(roomLbl);
	ctrlRow->addWidget(m_roomInput, 1);
	ctrlRow->addWidget(modeLbl);
	ctrlRow->addWidget(m_roomModeSelect);
	ctrlRow->addWidget(m_playersLbl);
	ctrlRow->addWidget(m_maxPlayersSelect);
	ctrlRow->addWidget(dmgLbl);
	ctrlRow->addWidget(m_damageSelect);
	ctrlRow->addWidget(timeLbl);
	ctrlRow->addWidget(m_timerSelect);
	roomsLayout->addLayout(ctrlRow);

	auto* actionRow = new QHBoxLayout();
	actionRow->setSpacing(8);
	m_relayCheckbox = new QCheckBox(QStringLiteral("Relay"), roomsCard);
	m_relayCheckbox->setChecked(true);
	m_joinBtn = new QPushButton(QStringLiteral("Join / Create"), roomsCard);
	m_joinBtn->setObjectName(QStringLiteral("BtnAccent"));
	m_leaveBtn = new QPushButton(QStringLiteral("Leave"), roomsCard);
	m_leaveBtn->setObjectName(QStringLiteral("BtnSecondary"));
	actionRow->addWidget(m_relayCheckbox);
	actionRow->addStretch(1);
	actionRow->addWidget(m_joinBtn);
	actionRow->addWidget(m_leaveBtn);
	roomsLayout->addLayout(actionRow);

	// Active Room Details
	m_activeRoomFrame = new QFrame(roomsCard);
	m_activeRoomFrame->setObjectName(QStringLiteral("ActiveRoomBox"));
	auto* activeLayout = new QVBoxLayout(m_activeRoomFrame);
	activeLayout->setContentsMargins(10, 8, 10, 8);
	activeLayout->setSpacing(6);

	m_activeRoomHeader = new QLabel(QStringLiteral("Not in a room."), m_activeRoomFrame);
	m_activeRoomHeader->setObjectName(QStringLiteral("ActiveRoomHeader"));
	activeLayout->addWidget(m_activeRoomHeader);

	m_playersList = new QListWidget(m_activeRoomFrame);
	m_playersList->setObjectName(QStringLiteral("PlayersList"));
	m_playersList->setSelectionMode(QAbstractItemView::NoSelection);
	m_playersList->setFocusPolicy(Qt::NoFocus);
	m_playersList->setMinimumHeight(92);
	m_playersList->hide();
	activeLayout->addWidget(m_playersList);

	roomsLayout->addWidget(m_activeRoomFrame, 1);

	m_readyBtn = new QPushButton(QStringLiteral("WAITING FOR PLAYERS..."), roomsCard);
	m_readyBtn->setObjectName(QStringLiteral("BtnReady"));
	m_readyBtn->setMinimumHeight(38);
	roomsLayout->addWidget(m_readyBtn);

	colLayout->addWidget(roomsCard, 1);

	outerCenter->addStretch(1);
	outerCenter->addWidget(column, 10);
	outerCenter->addStretch(1);
	scrollArea->setWidget(scrollHost);
	rootLayout->addWidget(scrollArea, 1);

	// --- Bottom Status Bar ---
	auto* statusBar = new QFrame(this);
	statusBar->setObjectName(QStringLiteral("LobbyStatusBar"));
	auto* statusLayout = new QHBoxLayout(statusBar);
	statusLayout->setContentsMargins(12, 6, 12, 6);
	statusLayout->setSpacing(8);

	m_statusDot = new QLabel(QStringLiteral("●"), statusBar);
	m_statusDot->setObjectName(QStringLiteral("StatusDot"));
	m_statusText = new QLabel(QStringLiteral("Disconnected"), statusBar);
	m_statusText->setObjectName(QStringLiteral("StatusText"));
	m_onlineCountLabel = new QLabel(statusBar);
	m_onlineCountLabel->setObjectName(QStringLiteral("BadgeMuted"));
	m_onlineCountLabel->hide();
	m_versionLabel = new QLabel(QStringLiteral("v%1").arg(QString::fromUtf8(LOBBY_CLIENT_VERSION)), statusBar);
	m_versionLabel->setObjectName(QStringLiteral("StatusDim"));

	statusLayout->addWidget(m_statusDot);
	statusLayout->addWidget(m_statusText);
	statusLayout->addStretch(1);
	statusLayout->addWidget(m_onlineCountLabel);
	statusLayout->addWidget(m_versionLabel);
	rootLayout->addWidget(statusBar);

	// Wire signals
	connect(m_connectBtn, &QPushButton::clicked, this, &LobbyWidget::onConnectClicked);
	connect(m_romsFolderBtn, &QPushButton::clicked, this, &LobbyWidget::onPickRomsFolderClicked);
	connect(m_gameSelect, &QComboBox::currentTextChanged, this, &LobbyWidget::onGameChanged);
	connect(m_roomsList, &QListWidget::itemSelectionChanged, this, &LobbyWidget::onRoomSelectionChanged);
	connect(m_roomsList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { onJoinCreateClicked(); });
	connect(m_joinBtn, &QPushButton::clicked, this, &LobbyWidget::onJoinCreateClicked);
	connect(m_leaveBtn, &QPushButton::clicked, this, &LobbyWidget::onLeaveClicked);
	connect(m_readyBtn, &QPushButton::clicked, this, &LobbyWidget::onReadyClicked);
	connect(m_roomModeSelect, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
		updateRoomModeControls();
		onRoomSettingsChanged();
	});
	connect(m_maxPlayersSelect, &QComboBox::currentTextChanged, this, &LobbyWidget::onRoomSettingsChanged);
	connect(m_damageSelect, &QComboBox::currentTextChanged, this, &LobbyWidget::onRoomSettingsChanged);
	connect(m_timerSelect, &QComboBox::currentTextChanged, this, &LobbyWidget::onRoomSettingsChanged);
}

void LobbyWidget::applyStyleSheet()
{
	setStyleSheet(QStringLiteral(R"(
#LobbyRoot, #LobbyScroll, #LobbyScrollHost {
	background-color: #12151c;
	color: #e8ecf4;
	font-family: "Segoe UI", "Roboto", sans-serif;
	font-size: 13px;
}
#TopBar, #LobbyStatusBar {
	background-color: #151922;
	border-bottom: 1px solid #2b3344;
}
#LobbyStatusBar {
	border-bottom: none;
	border-top: 1px solid #2b3344;
}
#AppTitle {
	font-size: 14px;
	font-weight: 700;
	letter-spacing: 1px;
	color: #e8ecf4;
}
#Card {
	background-color: #1b202b;
	border: 1px solid #2b3344;
	border-radius: 8px;
}
#CardTitle {
	font-size: 12px;
	font-weight: 700;
	color: #93a0b8;
	letter-spacing: 0.6px;
}
#FieldLabel {
	color: #93a0b8;
}
#BadgeMuted {
	background-color: #151922;
	border: 1px solid #2b3344;
	border-radius: 10px;
	padding: 2px 8px;
	color: #93a0b8;
	font-size: 11px;
	font-weight: 600;
}
#WarnBanner {
	background-color: #3b2e13;
	border: 1px solid #8a6417;
	border-radius: 6px;
	padding: 6px 10px;
	color: #facc15;
	font-size: 12px;
}
QLineEdit, QComboBox {
	background-color: #151922;
	color: #e8ecf4;
	border: 1px solid #2b3344;
	border-radius: 6px;
	padding: 5px 8px;
	selection-background-color: #3b82f6;
}
QLineEdit:focus, QComboBox:focus {
	border-color: #4f8cff;
}
QLineEdit:disabled, QComboBox:disabled {
	color: #66738c;
	background-color: #131720;
}
QComboBox QAbstractItemView {
	background-color: #1b202b;
	color: #e8ecf4;
	border: 1px solid #2b3344;
	selection-background-color: #25334a;
}
QCheckBox {
	color: #e8ecf4;
	spacing: 6px;
}
QListWidget#RoomsList, QListWidget#PlayersList {
	background-color: #151922;
	border: 1px solid #2b3344;
	border-radius: 6px;
	color: #e8ecf4;
	outline: none;
}
QListWidget#RoomsList::item {
	padding: 6px 8px;
	border-radius: 4px;
}
QListWidget#RoomsList::item:hover {
	background-color: #242b3a;
}
QListWidget#RoomsList::item:selected {
	background-color: #25334a;
	color: #ffffff;
}
QListWidget#PlayersList::item {
	padding: 5px 8px;
}
#ActiveRoomBox {
	background-color: #151922;
	border: 1px solid #2b3344;
	border-radius: 6px;
}
#ActiveRoomHeader {
	color: #93a0b8;
	font-weight: 600;
}
QPushButton {
	background-color: #242b3a;
	color: #e8ecf4;
	border: 1px solid #2b3344;
	border-radius: 6px;
	padding: 6px 12px;
	font-weight: 600;
}
QPushButton:hover {
	background-color: #2e374b;
}
QPushButton:focus {
	border-color: #4f8cff;
}
QPushButton:disabled {
	background-color: #191e28;
	color: #66738c;
	border-color: #232938;
}
QPushButton#BtnPrimary, QPushButton#BtnAccent {
	background-color: #3b82f6;
	border-color: #3b82f6;
	color: #ffffff;
}
QPushButton#BtnPrimary:hover, QPushButton#BtnAccent:hover {
	background-color: #2563eb;
}
QPushButton#BtnDanger {
	background-color: #dc2626;
	border-color: #dc2626;
	color: #ffffff;
}
QPushButton#BtnDanger:hover {
	background-color: #b91c1c;
}
QPushButton#BtnReady[readyState="ready"] {
	background-color: #2e7d32;
	border-color: #2e7d32;
	color: #ffffff;
}
QPushButton#BtnReady[readyState="ready"]:hover {
	background-color: #256628;
}
QPushButton#BtnReady[readyState="unready"] {
	background-color: #dc2626;
	border-color: #dc2626;
	color: #ffffff;
}
QPushButton#BtnReady[readyState="unready"]:hover {
	background-color: #b91c1c;
}
QPushButton#BtnGhost {
	background-color: transparent;
	border: 1px solid #2b3344;
	color: #c5d0e4;
	padding: 4px 10px;
}
QPushButton#BtnGhost:hover {
	background-color: #242b3a;
	color: #ffffff;
}
#StatusText {
	color: #c5d0e4;
	font-size: 12px;
}
#StatusDim {
	color: #66738c;
	font-size: 11px;
}
)"));
}

void LobbyWidget::loadSavedPrefs()
{
	m_updatingControls = true;
	const QString savedName = QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_LOBBY_NAME));
	m_nameInput->setText(savedName.isEmpty() ? QStringLiteral("Player") : savedName);
	m_ipInput->setText(QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_LOBBY_IP)));

	const QString savedGame = QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_LOBBY_GAME));
	if(LobbyRomUtils::IsSupportedGame(savedGame))
	{
		m_gameSelect->setCurrentText(savedGame);
	}
	const QString savedRoom = QString::fromUtf8(CAppConfig::GetInstance().GetPreferenceString(PREF_LOBBY_ROOM));
	if(!savedRoom.isEmpty())
	{
		m_roomInput->setText(savedRoom);
	}
	m_relayCheckbox->setChecked(CAppConfig::GetInstance().GetPreferenceBoolean(PREF_LOBBY_RELAY));
	m_updatingControls = false;
}

void LobbyWidget::savePrefs()
{
	CAppConfig::GetInstance().SetPreferenceString(PREF_LOBBY_NAME, m_nameInput->text().trimmed().toUtf8().constData());
	CAppConfig::GetInstance().SetPreferenceString(PREF_LOBBY_IP, m_ipInput->text().trimmed().toUtf8().constData());
	CAppConfig::GetInstance().SetPreferenceString(PREF_LOBBY_GAME, m_gameSelect->currentText().toUtf8().constData());
	CAppConfig::GetInstance().SetPreferenceString(PREF_LOBBY_ROOM, m_roomInput->text().trimmed().toUtf8().constData());
	CAppConfig::GetInstance().SetPreferenceBoolean(PREF_LOBBY_RELAY, m_relayCheckbox->isChecked());
	CAppConfig::GetInstance().Save();
}

void LobbyWidget::refreshRomStatus()
{
	const QString gameId = m_gameSelect->currentText();
	const QStringList missing = LobbyRomUtils::GetMissingRomFiles(gameId);

	if(!m_serverConfigured)
	{
		m_warningBanner->setText(QStringLiteral("Lobby server is not configured in this build (missing LOBBY_SERVER_URL / LOBBY_SECRET)."));
		m_warningBanner->show();
	}
	else if(!missing.isEmpty())
	{
		const QString romsDir = QString::fromStdString(Framework::PathUtils::GetNativeStringFromPath(LobbyRomUtils::GetArcadeRomsDir()));
		m_warningBanner->setText(
		    QStringLiteral("Missing ROM files in %1: %2").arg(romsDir, missing.join(QStringLiteral(", "))));
		m_warningBanner->show();
	}
	else
	{
		m_warningBanner->hide();
	}

	if(LobbyRomUtils::UsesRomHash(gameId))
	{
		m_romHash = missing.isEmpty() ? LobbyRomUtils::ComputeRomHash(gameId) : QString();
		if(!m_romHash.isEmpty())
		{
			m_romHashLabel->setText(QStringLiteral("ROM: %1").arg(m_romHash));
			m_romHashLabel->show();
		}
		else
		{
			m_romHashLabel->setText(QStringLiteral("ROM: missing"));
			m_romHashLabel->show();
		}
	}
	else
	{
		m_romHash.clear();
		m_romHashLabel->hide();
	}
}

void LobbyWidget::onPickRomsFolderClicked()
{
	const QString currentDir = QString::fromStdString(Framework::PathUtils::GetNativeStringFromPath(LobbyRomUtils::GetArcadeRomsDir()));
	const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("Select Arcade ROMs Folder"), currentDir);
	if(chosen.isEmpty()) return;

	CAppConfig::GetInstance().SetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY, QStringToPath(chosen));
	CAppConfig::GetInstance().Save();
	refreshRomStatus();
}

void LobbyWidget::onGameChanged()
{
	if(m_updatingControls) return;
	refreshRomStatus();
}

void LobbyWidget::onConnectClicked()
{
	if(m_connectionState == QLatin1String("connected") || m_connectionState == QLatin1String("connecting"))
	{
		m_p2pProber->stop();
		m_socket->disconnectFromServer();
		handleLeftRoom();
		m_rooms.clear();
		renderRooms(false);
		m_onlineCountLabel->hide();
		setConnectionState(QStringLiteral("disconnected"), QStringLiteral("Disconnected"));
		return;
	}

	if(!m_serverConfigured)
	{
		QMessageBox::warning(this, QStringLiteral("Lobby Not Configured"),
		                     QStringLiteral("This build of Play! was compiled without LOBBY_SERVER_URL / LOBBY_SECRET."));
		return;
	}

	const QString ip = m_ipInput->text().trimmed();
	if(!ip.isEmpty() && !LobbyP2PProber::isValidIpOrIpPort(ip))
	{
		QMessageBox::warning(this, QStringLiteral("Invalid IP"),
		                     QStringLiteral("Enter a valid IP or IP:Port (or leave blank for auto-detection)."));
		return;
	}

	const QString gameId = m_gameSelect->currentText();
	refreshRomStatus();
	const QStringList missing = LobbyRomUtils::GetMissingRomFiles(gameId);
	if(!missing.isEmpty())
	{
		QMessageBox::warning(this, QStringLiteral("Missing ROM Files"),
		                     QStringLiteral("Missing required files for %1:\n\n- %2\n\nClick \"ROMs Folder...\" to select your arcaderoms directory.")
		                         .arg(gameId, missing.join(QStringLiteral("\n- "))));
		return;
	}

	if(LobbyRomUtils::UsesRomHash(gameId) && m_romHash.isEmpty())
	{
		QMessageBox::warning(this, QStringLiteral("ROM Hash Error"),
		                     QStringLiteral("Could not compute ROM hash for %1. Verify your .zip and .chd files.").arg(gameId));
		return;
	}

	savePrefs();
	m_connectedGame = gameId;

	QJsonObject auth;
	auth.insert(QStringLiteral("token"), QString::fromUtf8(LOBBY_SECRET));
	auth.insert(QStringLiteral("version"), QString::fromUtf8(LOBBY_CLIENT_VERSION));
	auth.insert(QStringLiteral("playVersion"), QString::fromUtf8(PLAY_VERSION));
	auth.insert(QStringLiteral("game"), gameId);
	if(!m_romHash.isEmpty())
	{
		auth.insert(QStringLiteral("romHash"), m_romHash);
	}

	setConnectionState(QStringLiteral("connecting"), QStringLiteral("Connecting..."));
	m_socket->connectToServer(QString::fromUtf8(LOBBY_SERVER_URL), auth);
}

void LobbyWidget::setConnectionState(const QString& state, const QString& statusText)
{
	m_connectionState = state;
	if(!statusText.isEmpty())
	{
		m_statusText->setText(statusText);
	}

	if(state == QLatin1String("connected"))
	{
		m_statusDot->setStyleSheet(QStringLiteral("color: #4ade80;"));
		m_connectBtn->setText(QStringLiteral("Disconnect"));
		m_connectBtn->setObjectName(QStringLiteral("BtnDanger"));
	}
	else if(state == QLatin1String("connecting"))
	{
		m_statusDot->setStyleSheet(QStringLiteral("color: #facc15;"));
		m_connectBtn->setText(QStringLiteral("Cancel"));
		m_connectBtn->setObjectName(QStringLiteral("BtnSecondary"));
	}
	else
	{
		m_statusDot->setStyleSheet(QStringLiteral("color: #66738c;"));
		m_connectBtn->setText(QStringLiteral("Connect"));
		m_connectBtn->setObjectName(QStringLiteral("BtnPrimary"));
	}
	// Re-polish connect button so objectName style updates immediately
	m_connectBtn->style()->unpolish(m_connectBtn);
	m_connectBtn->style()->polish(m_connectBtn);

	updateControlsState();
}

void LobbyWidget::updateRoomModeControls()
{
	const QString modeVal = m_roomModeSelect ? m_roomModeSelect->currentData().toString() : QStringLiteral("standard");
	const bool isQueue = (modeVal == QLatin1String("queue_4") || modeVal == QLatin1String("queue_2"));
	const int minP = (modeVal == QLatin1String("queue_4")) ? 4 : 2;
	const int maxP = isQueue ? 8 : 4;
	if(m_playersLbl) m_playersLbl->setVisible(true);
	if(m_maxPlayersSelect)
	{
		m_maxPlayersSelect->setVisible(true);
		const int curVal = m_maxPlayersSelect->currentText().toInt();
		int nextVal = (isQueue != m_lastModeIsQueue) ? (isQueue ? 8 : 4) : curVal;
		if(nextVal < minP || nextVal > maxP) nextVal = isQueue ? qBound(minP, curVal > 0 ? curVal : 8, maxP) : 4;
		const bool prevBlock = m_maxPlayersSelect->blockSignals(true);
		m_maxPlayersSelect->clear();
		for(int n = minP; n <= maxP; ++n)
		{
			m_maxPlayersSelect->addItem(QString::number(n));
		}
		m_maxPlayersSelect->setCurrentText(QString::number(nextVal));
		m_maxPlayersSelect->blockSignals(prevBlock);
	}
	m_lastModeIsQueue = isQueue;
	if(isQueue && m_relayEnabledOnServer)
	{
		m_relayCheckbox->setChecked(true);
	}
	const bool connected = (m_connectionState == QLatin1String("connected"));
	const bool inRoom = connected && !m_currentRoomId.isEmpty();
	m_relayCheckbox->setEnabled(connected && !inRoom && m_relayEnabledOnServer && !isQueue);
}

void LobbyWidget::updateControlsState()
{
	const bool connected = (m_connectionState == QLatin1String("connected"));
	const bool disconnected = (m_connectionState == QLatin1String("disconnected"));
	const bool inRoom = connected && !m_currentRoomId.isEmpty();
	const bool soloHost = isSoloHostInCurrentRoom();
	const QString modeVal = m_roomModeSelect ? m_roomModeSelect->currentData().toString() : QStringLiteral("standard");
	const bool modeIsQueue = (modeVal == QLatin1String("queue_4") || modeVal == QLatin1String("queue_2"));

	m_nameInput->setEnabled(disconnected);
	m_ipInput->setEnabled(disconnected);
	m_gameSelect->setEnabled(disconnected);
	m_romsFolderBtn->setEnabled(disconnected);

	m_roomInput->setEnabled(connected && !inRoom);
	if(m_roomModeSelect) m_roomModeSelect->setEnabled(connected && !inRoom);
	m_maxPlayersSelect->setEnabled(connected && (!inRoom || soloHost));
	m_damageSelect->setEnabled(connected && (!inRoom || soloHost));
	m_timerSelect->setEnabled(connected && (!inRoom || soloHost));
	m_relayCheckbox->setEnabled(connected && !inRoom && m_relayEnabledOnServer && !modeIsQueue);

	m_joinBtn->setEnabled(connected && !inRoom);
	m_leaveBtn->setEnabled(inRoom);

	const QJsonObject* active = inRoom ? findRoomById(m_currentRoomId) : nullptr;
	const bool isQueueRoom = active && active->value(QStringLiteral("roomType")).toString() == QLatin1String("queue");
	const bool sessionActive = active && active->value(QStringLiteral("sessionActive")).toBool(false);
	const int count = active ? active->value(QStringLiteral("count")).toInt(0) : 0;
	const int maxPlayers = active ? active->value(QStringLiteral("maxPlayers")).toInt(4) : 4;

	if(!inRoom)
	{
		m_readyBtn->setEnabled(false);
		m_readyBtn->setText(QStringLiteral("WAITING FOR PLAYERS..."));
		m_readyBtn->setProperty("readyState", QStringLiteral("idle"));
	}
	else if(isQueueRoom)
	{
		if(sessionActive)
		{
			QString myPlayState = QStringLiteral("idle");
			if(m_selfMemberId > 0)
			{
				const QJsonArray players = active->value(QStringLiteral("players")).toArray();
				for(const QJsonValue& pv : players)
				{
					const QJsonObject p = pv.toObject();
					if(p.value(QStringLiteral("memberId")).toInt(0) == m_selfMemberId)
					{
						myPlayState = p.value(QStringLiteral("playState")).toString(QStringLiteral("idle"));
						break;
					}
				}
			}
			if(myPlayState != QLatin1String("idle"))
			{
				m_readyBtn->setEnabled(false);
				if(myPlayState == QLatin1String("booting")) m_readyBtn->setText(QStringLiteral("LAUNCHING..."));
				else if(myPlayState == QLatin1String("observing")) m_readyBtn->setText(QStringLiteral("SPECTATING"));
				else if(myPlayState == QLatin1String("standby")) m_readyBtn->setText(QStringLiteral("IN QUEUE (STANDBY)"));
				else m_readyBtn->setText(QStringLiteral("IN GAME"));
				m_readyBtn->setProperty("readyState", QStringLiteral("idle"));
			}
			else
			{
				bool hasOpenSeat = false;
				bool isSeated = false;
				const QJsonArray seats = active->value(QStringLiteral("seats")).toArray();
				for(const QJsonValue& sv : seats)
				{
					const QJsonObject s = sv.toObject();
					if(!s.value(QStringLiteral("occupied")).toBool(false))
					{
						hasOpenSeat = true;
					}
					else if(m_selfMemberId > 0 && s.value(QStringLiteral("memberId")).toInt(0) == m_selfMemberId)
					{
						isSeated = true;
					}
				}
				if(m_selfMemberId <= 0 && active->value(QStringLiteral("queue")).toArray().isEmpty())
				{
					isSeated = true;
				}
				m_readyBtn->setEnabled(true);
				m_readyBtn->setText((hasOpenSeat || isSeated) ? QStringLiteral("JOIN GAME") : QStringLiteral("QUEUE & SPECTATE"));
				m_readyBtn->setProperty("readyState", QStringLiteral("ready"));
			}
		}
		else if(count >= 1)
		{
			const QJsonArray players = active->value(QStringLiteral("players")).toArray();
			const int hostMemberId = !players.isEmpty() ? players[0].toObject().value(QStringLiteral("memberId")).toInt(0) : 0;
			const bool isHost = (count == 1) || ((m_selfMemberId > 0 && hostMemberId > 0) ? (hostMemberId == m_selfMemberId) : (m_selfSlot == 1));
			if(isHost)
			{
				m_readyBtn->setEnabled(true);
				m_readyBtn->setText(QStringLiteral("START GAME"));
				m_readyBtn->setProperty("readyState", QStringLiteral("ready"));
			}
			else
			{
				m_readyBtn->setEnabled(false);
				m_readyBtn->setText(QStringLiteral("WAITING FOR HOST..."));
				m_readyBtn->setProperty("readyState", QStringLiteral("idle"));
			}
		}
		else
		{
			m_readyBtn->setEnabled(false);
			m_readyBtn->setText(QStringLiteral("WAITING FOR PLAYERS..."));
			m_readyBtn->setProperty("readyState", QStringLiteral("idle"));
		}
	}
	else
	{
		const bool roomFull = active && (count >= maxPlayers);
		m_readyBtn->setEnabled(roomFull);
		if(!roomFull)
		{
			m_readyBtn->setText(QStringLiteral("WAITING FOR PLAYERS (%1/%2)...").arg(count).arg(maxPlayers));
			m_readyBtn->setProperty("readyState", QStringLiteral("idle"));
		}
		else if(m_selfReady)
		{
			m_readyBtn->setText(QStringLiteral("UNREADY"));
			m_readyBtn->setProperty("readyState", QStringLiteral("unready"));
		}
		else
		{
			m_readyBtn->setText(QStringLiteral("READY"));
			m_readyBtn->setProperty("readyState", QStringLiteral("ready"));
		}
	}
	m_readyBtn->style()->unpolish(m_readyBtn);
	m_readyBtn->style()->polish(m_readyBtn);
}

const QJsonObject* LobbyWidget::findRoomById(const QString& roomId) const
{
	if(roomId.isEmpty()) return nullptr;
	for(const QJsonObject& r : m_rooms)
	{
		if(r.value(QStringLiteral("id")).toString() == roomId)
		{
			return &r;
		}
	}
	return nullptr;
}

bool LobbyWidget::isSoloHostInCurrentRoom() const
{
	if(m_connectionState != QLatin1String("connected") || m_currentRoomId.isEmpty()) return false;
	const QJsonObject* r = findRoomById(m_currentRoomId);
	if(!r) return false;
	return r->value(QStringLiteral("count")).toInt(0) == 1 && m_selfSlot == 1;
}

void LobbyWidget::onRoomSelectionChanged()
{
	if(!m_currentRoomId.isEmpty()) return;
	auto* item = m_roomsList->currentItem();
	if(!item) return;

	const QString roomId = item->data(Qt::UserRole).toString();
	const QJsonObject* r = findRoomById(roomId);
	if(!r) return;

	m_updatingControls = true;
	m_roomInput->setText(roomId);
	const bool isQueue = r->value(QStringLiteral("roomType")).toString() == QLatin1String("queue");
	const int activeSeats = r->value(QStringLiteral("activeSeats")).toInt(4);
	if(m_roomModeSelect)
	{
		const QString targetMode = isQueue ? (activeSeats == 2 ? QStringLiteral("queue_2") : QStringLiteral("queue_4")) : QStringLiteral("standard");
		int idx = m_roomModeSelect->findData(targetMode);
		if(idx >= 0) m_roomModeSelect->setCurrentIndex(idx);
	}
	updateRoomModeControls();
	m_maxPlayersSelect->setCurrentText(QString::number(r->value(QStringLiteral("maxPlayers")).toInt(isQueue ? 8 : 4)));
	m_damageSelect->setCurrentText(QString::number(r->value(QStringLiteral("damageLevel")).toInt(2)));
	m_timerSelect->setCurrentText(QString::number(r->value(QStringLiteral("timer")).toInt(180)));
	m_relayCheckbox->setChecked(isQueue ? true : r->value(QStringLiteral("useRelay")).toBool(true));
	m_updatingControls = false;
}

void LobbyWidget::onJoinCreateClicked()
{
	if(m_connectionState != QLatin1String("connected") || !m_currentRoomId.isEmpty()) return;

	const QString roomId = m_roomInput->text().trimmed();
	if(roomId.isEmpty())
	{
		QMessageBox::warning(this, QStringLiteral("Room Name Required"), QStringLiteral("Please enter a room name."));
		return;
	}

	savePrefs();

	const QString modeVal = m_roomModeSelect ? m_roomModeSelect->currentData().toString() : QStringLiteral("standard");
	const bool isQueue = (modeVal == QLatin1String("queue_4") || modeVal == QLatin1String("queue_2"));
	const int activeSeats = (modeVal == QLatin1String("queue_2")) ? 2 : (isQueue ? 4 : m_maxPlayersSelect->currentText().toInt());

	QJsonObject payload;
	payload.insert(QStringLiteral("roomId"), roomId);
	payload.insert(QStringLiteral("name"), m_nameInput->text().trimmed().isEmpty() ? QStringLiteral("Player") : m_nameInput->text().trimmed());
	payload.insert(QStringLiteral("ip"), m_ipInput->text().trimmed());
	payload.insert(QStringLiteral("roomType"), isQueue ? QStringLiteral("queue") : QStringLiteral("standard"));
	payload.insert(QStringLiteral("activeSeats"), activeSeats);
	payload.insert(QStringLiteral("maxPlayers"), m_maxPlayersSelect->currentText().toInt());
	payload.insert(QStringLiteral("damageLevel"), m_damageSelect->currentText().toInt());
	payload.insert(QStringLiteral("timer"), m_timerSelect->currentText().toInt());
	payload.insert(QStringLiteral("useRelay"), isQueue ? true : m_relayCheckbox->isChecked());
	payload.insert(QStringLiteral("playVersion"), QString::fromUtf8(PLAY_VERSION));
	payload.insert(QStringLiteral("game"), m_connectedGame);
	if(!m_romHash.isEmpty())
	{
		payload.insert(QStringLiteral("romHash"), m_romHash);
	}

	m_socket->emitEvent(QStringLiteral("join_room"), payload);
}

void LobbyWidget::onLeaveClicked()
{
	if(m_connectionState != QLatin1String("connected") || m_currentRoomId.isEmpty()) return;
	m_socket->emitEvent(QStringLiteral("leave_room"));
}

void LobbyWidget::onReadyClicked()
{
	if(m_connectionState != QLatin1String("connected") || m_currentRoomId.isEmpty()) return;
	m_socket->emitEvent(QStringLiteral("toggle_ready"));
}

void LobbyWidget::onRoomSettingsChanged()
{
	if(m_updatingControls || !isSoloHostInCurrentRoom()) return;

	const QString modeVal = m_roomModeSelect ? m_roomModeSelect->currentData().toString() : QStringLiteral("standard");
	const bool isQueue = (modeVal == QLatin1String("queue_4") || modeVal == QLatin1String("queue_2"));
	const int activeSeats = (modeVal == QLatin1String("queue_2")) ? 2 : (isQueue ? 4 : m_maxPlayersSelect->currentText().toInt());

	QJsonObject payload;
	payload.insert(QStringLiteral("roomId"), m_currentRoomId);
	payload.insert(QStringLiteral("activeSeats"), activeSeats);
	payload.insert(QStringLiteral("maxPlayers"), m_maxPlayersSelect->currentText().toInt());
	payload.insert(QStringLiteral("damageLevel"), m_damageSelect->currentText().toInt());
	payload.insert(QStringLiteral("timer"), m_timerSelect->currentText().toInt());
	m_socket->emitEvent(QStringLiteral("update_room_settings"), payload);
}

void LobbyWidget::onSocketConnected()
{
	setConnectionState(QStringLiteral("connected"), QStringLiteral("Connected (%1)").arg(m_connectedGame));
	m_roomsTitleLabel->setText(QStringLiteral("LOBBY ROOMS (%1)").arg(m_connectedGame));
}

void LobbyWidget::onSocketConnectError(const QString& message, bool isServerRejection)
{
	m_p2pProber->stop();
	handleLeftRoom();
	m_rooms.clear();
	renderRooms(false);
	m_onlineCountLabel->hide();
	setConnectionState(QStringLiteral("disconnected"), QStringLiteral("Connection failed"));
	QMessageBox::critical(this, isServerRejection ? QStringLiteral("Connection Rejected") : QStringLiteral("Connection Error"), message);
}

void LobbyWidget::onSocketDisconnected(const QString& reason)
{
	m_p2pProber->stop();
	m_selfMemberId = 0;
	handleLeftRoom();
	m_rooms.clear();
	renderRooms(false);
	m_onlineCountLabel->hide();
	if(m_connectionState != QLatin1String("disconnected"))
	{
		setConnectionState(QStringLiteral("disconnected"),
		                   reason.isEmpty() ? QStringLiteral("Disconnected") : QStringLiteral("Disconnected (%1)").arg(reason));
	}
}

void LobbyWidget::onSocketReconnecting(int attempt, int maxAttempts)
{
	setConnectionState(QStringLiteral("connecting"),
	                   QStringLiteral("Reconnecting (%1/%2)...").arg(attempt).arg(maxAttempts));
}

void LobbyWidget::onSocketEvent(const QString& eventName, const QJsonValue& payload)
{
	if(eventName == QLatin1String("server_info") && payload.isObject())
	{
		const QJsonObject info = payload.toObject();
		const int selfId = info.value(QStringLiteral("selfMemberId")).toInt(0);
		if(selfId > 0) m_selfMemberId = selfId;
		const QString serverGame = info.value(QStringLiteral("game")).toString();
		if(LobbyRomUtils::IsSupportedGame(serverGame))
		{
			m_connectedGame = serverGame;
			m_roomsTitleLabel->setText(QStringLiteral("LOBBY ROOMS (%1)").arg(m_connectedGame));
		}
		if(info.contains(QStringLiteral("relayAvailable")) || info.contains(QStringLiteral("relayEnabled")))
		{
			m_relayEnabledOnServer = info.contains(QStringLiteral("relayAvailable"))
			                             ? info.value(QStringLiteral("relayAvailable")).toBool(true)
			                             : info.value(QStringLiteral("relayEnabled")).toBool(true);
			if(!m_relayEnabledOnServer)
			{
				m_relayCheckbox->setChecked(false);
			}
		}
		updateRoomModeControls();
		updateControlsState();
	}
	else if(eventName == QLatin1String("online_count"))
	{
		const int count = payload.toInt(-1);
		if(count >= 0)
		{
			m_onlineCountLabel->setText(QStringLiteral("%1 online").arg(count));
			m_onlineCountLabel->show();
		}
	}
	else if(eventName == QLatin1String("rooms_update") && payload.isArray())
	{
		m_rooms.clear();
		for(const QJsonValue& v : payload.toArray())
		{
			if(v.isObject()) m_rooms.append(v.toObject());
		}
		renderRooms(true);
	}
	else if(eventName == QLatin1String("joined_room") && payload.isObject())
	{
		const QJsonObject obj = payload.toObject();
		m_currentRoomId = obj.value(QStringLiteral("roomId")).toString();
		m_currentRoomUseRelay = obj.value(QStringLiteral("useRelay")).toBool(true);
		m_selfSlot = obj.value(QStringLiteral("selfSlot")).toInt(0);
		const int selfId = obj.value(QStringLiteral("selfMemberId")).toInt(0);
		if(selfId > 0) m_selfMemberId = selfId;
		m_selfReady = false;
		m_p2pBySlot = QJsonObject();
		if(m_currentRoomUseRelay)
		{
			m_p2pProber->stop();
		}
		renderRooms(false);
		m_statusText->setText(QStringLiteral("In room: %1").arg(m_currentRoomId));
	}
	else if(eventName == QLatin1String("p2p_peers") && payload.isObject())
	{
		const QJsonObject obj = payload.toObject();
		const QString rId = obj.value(QStringLiteral("roomId")).toString();
		const QString selfTarget = obj.value(QStringLiteral("selfTarget")).toString();
		const QJsonArray peers = obj.value(QStringLiteral("peers")).toArray();
		if(rId.isEmpty() || rId != m_currentRoomId)
		{
			m_p2pProber->stop();
			return;
		}
		if(obj.contains(QStringLiteral("selfSlot")) && !obj.value(QStringLiteral("selfSlot")).isNull())
		{
			m_selfSlot = obj.value(QStringLiteral("selfSlot")).toInt(m_selfSlot);
		}
		m_p2pProber->startOrUpdate(rId, m_selfSlot > 0 ? m_selfSlot : 1, selfTarget, peers);
	}
	else if(eventName == QLatin1String("left_room"))
	{
		handleLeftRoom();
		renderRooms(false);
		if(m_connectionState == QLatin1String("connected"))
		{
			m_statusText->setText(QStringLiteral("Connected (%1)").arg(m_connectedGame));
		}
	}
	else if(eventName == QLatin1String("error_msg"))
	{
		const QString msg = payload.toString(QStringLiteral("Lobby error"));
		QMessageBox::warning(this, QStringLiteral("Lobby"), msg);
	}
	else if(eventName == QLatin1String("launch_game") && payload.isObject())
	{
		handleLaunchGame(payload.toObject());
	}
	else if(eventName == QLatin1String("queue_assign") && payload.isObject())
	{
		handleQueueAssign(payload.toObject());
	}
	else if(eventName == QLatin1String("queue_snap_arm") && payload.isObject())
	{
		const QJsonObject d = payload.toObject();
		m_queueSnapArmed = d.value(QStringLiteral("armed")).toBool(false);
		m_queueSnapUploadPath = d.value(QStringLiteral("snapPath")).toString();
		const QString srvSid = d.value(QStringLiteral("socketId")).toString();
		if(!srvSid.isEmpty()) m_queueSnapSocketId = srvSid;
		sendQueueCtrlCmd(QStringLiteral("SNAP_ARM %1").arg(m_queueSnapArmed ? 1 : 0));
	}
	else if(eventName == QLatin1String("queue_spectate_snap") && payload.isObject())
	{
		downloadAndSpectateSnapshot(payload.toObject());
	}
	else if(eventName == QLatin1String("peer_left") && payload.isObject())
	{
		const QJsonObject d = payload.toObject();
		const int slot = d.value(QStringLiteral("slot")).toInt(0);
		const quint32 sid = static_cast<quint32>(d.value(QStringLiteral("senderId")).toDouble(0));
		if(slot >= 1 && slot <= 4)
		{
			sendQueueCtrlCmd(QStringLiteral("PEER_LEFT %1 %2").arg(slot - 1).arg(sid, 0, 16));
		}
	}
}

void LobbyWidget::onP2PProbeUpdated(const QString& roomId, const QJsonObject& bySlot, const QJsonObject& reportById)
{
	if(m_socket->isConnected())
	{
		QJsonObject payload;
		payload.insert(QStringLiteral("roomId"), roomId);
		payload.insert(QStringLiteral("rtts"), reportById);
		m_socket->emitEvent(QStringLiteral("p2p_rtts"), payload);
	}
	if(roomId == m_currentRoomId)
	{
		m_p2pBySlot = bySlot;
		renderActiveRoom(findRoomById(m_currentRoomId));
	}
}

void LobbyWidget::handleLeftRoom()
{
	m_p2pProber->stop();
	stopQueueCtrlSocket();
	m_currentRoomId.clear();
	m_selfSlot = 0;
	m_selfReady = false;
	m_p2pBySlot = QJsonObject();
	updateControlsState();
}

void LobbyWidget::renderRooms(bool checkLeftRoom)
{
	QString selectedRoomId;
	if(auto* cur = m_roomsList->currentItem())
	{
		selectedRoomId = cur->data(Qt::UserRole).toString();
	}

	m_roomsList->blockSignals(true);
	m_roomsList->clear();

	if(m_connectionState == QLatin1String("connected"))
	{
		m_roomCountBadge->setText(m_rooms.size() == 1 ? QStringLiteral("1 room") : QStringLiteral("%1 rooms").arg(m_rooms.size()));
		m_roomCountBadge->show();
	}
	else
	{
		m_roomCountBadge->hide();
	}

	for(const QJsonObject& r : m_rooms)
	{
		const QString id = r.value(QStringLiteral("id")).toString();
		const int count = r.value(QStringLiteral("count")).toInt(0);
		const int maxP = r.value(QStringLiteral("maxPlayers")).toInt(4);
		const int dmg = r.value(QStringLiteral("damageLevel")).toInt(2);
		const int timer = r.value(QStringLiteral("timer")).toInt(180);
		const bool relay = r.value(QStringLiteral("useRelay")).toBool(true);
		const QString hash = r.value(QStringLiteral("romHash")).toString();

		const bool isQueue = r.value(QStringLiteral("roomType")).toString() == QLatin1String("queue");
		const int activeSeats = r.value(QStringLiteral("activeSeats")).toInt(maxP);
		const bool sessionActive = r.value(QStringLiteral("sessionActive")).toBool(false);
		QString modeLabel = isQueue
		                        ? (activeSeats == 2 ? QStringLiteral("Queue 1v1") : QStringLiteral("Queue 2v2"))
		                        : (relay ? QStringLiteral("Relay") : QStringLiteral("P2P"));
		if(isQueue && sessionActive) modeLabel += QStringLiteral(" LIVE");

		QString label = QStringLiteral("%1   [%2]   %3/%4   Dmg %5   %6s")
		                    .arg(id, modeLabel)
		                    .arg(count)
		                    .arg(maxP)
		                    .arg(dmg)
		                    .arg(timer);
		if(!hash.isEmpty())
		{
			label += QStringLiteral("   (%1)").arg(hash);
		}
		if(id == m_currentRoomId)
		{
			label = QStringLiteral("▶ ") + label;
		}

		auto* item = new QListWidgetItem(label, m_roomsList);
		item->setData(Qt::UserRole, id);
		if(id == selectedRoomId || id == m_currentRoomId)
		{
			m_roomsList->setCurrentItem(item);
		}
	}
	m_roomsList->blockSignals(false);

	const QJsonObject* active = m_currentRoomId.isEmpty() ? nullptr : findRoomById(m_currentRoomId);
	if(checkLeftRoom && !m_currentRoomId.isEmpty() && !active)
	{
		handleLeftRoom();
	}

	renderActiveRoom(active);
	updateControlsState();
}

void LobbyWidget::renderActiveRoom(const QJsonObject* activeRoom)
{
	if(m_currentRoomId.isEmpty())
	{
		m_activeRoomHeader->setText(QStringLiteral("Not in a room."));
		m_playersList->clear();
		m_playersList->hide();
		return;
	}

	if(!activeRoom)
	{
		m_activeRoomHeader->setText(QStringLiteral("Room: %1 (loading...)").arg(m_currentRoomId));
		m_playersList->hide();
		return;
	}

	const int count = activeRoom->value(QStringLiteral("count")).toInt(0);
	const int maxP = activeRoom->value(QStringLiteral("maxPlayers")).toInt(4);
	const int dmg = activeRoom->value(QStringLiteral("damageLevel")).toInt(2);
	const int timer = activeRoom->value(QStringLiteral("timer")).toInt(180);
	const bool relay = activeRoom->value(QStringLiteral("useRelay")).toBool(true);
	m_currentRoomUseRelay = relay;

	const bool isQueue = activeRoom->value(QStringLiteral("roomType")).toString() == QLatin1String("queue");
	const int activeSeats = activeRoom->value(QStringLiteral("activeSeats")).toInt(maxP);
	const bool sessionActive = activeRoom->value(QStringLiteral("sessionActive")).toBool(false);

	if(isQueue)
	{
		QString hdr = QStringLiteral("Room: %1  •  %2/%3  •  %4%5  •  Dmg %6  •  %7s")
		                  .arg(m_currentRoomId)
		                  .arg(count)
		                  .arg(maxP)
		                  .arg(activeSeats == 2 ? QStringLiteral("Queue 1v1") : QStringLiteral("Queue 2v2"))
		                  .arg(sessionActive ? QStringLiteral(" [LIVE]") : QString())
		                  .arg(dmg)
		                  .arg(timer);
		m_activeRoomHeader->setText(hdr);

		m_playersList->clear();
		const QJsonArray seats = activeRoom->value(QStringLiteral("seats")).toArray();
		for(const QJsonValue& sv : seats)
		{
			const QJsonObject s = sv.toObject();
			const int slot = s.value(QStringLiteral("slot")).toInt(1);
			const bool occ = s.value(QStringLiteral("occupied")).toBool(false);
			if(!occ)
			{
				auto* item = new QListWidgetItem(QStringLiteral("Cab %1   (Open Seat)").arg(slot), m_playersList);
				item->setForeground(QColor(QStringLiteral("#66738c")));
				continue;
			}
			const QString name = s.value(QStringLiteral("name")).toString(QStringLiteral("Player"));
			const QString ps = s.value(QStringLiteral("playState")).toString();
			QString line = QStringLiteral("Cab %1   %2").arg(slot).arg(name);
			if(!s.value(QStringLiteral("rttMs")).isNull() && s.value(QStringLiteral("rttMs")).isDouble())
			{
				line += QStringLiteral("   (%1ms)").arg(s.value(QStringLiteral("rttMs")).toInt());
			}
			line += sessionActive ? (ps == QLatin1String("booting") ? QStringLiteral("   BOOTING") : QStringLiteral("   PLAYING")) : QStringLiteral("   SEATED");
			auto* item = new QListWidgetItem(line, m_playersList);
			item->setForeground(QColor(QStringLiteral("#86efac")));
		}
		const QJsonArray queue = activeRoom->value(QStringLiteral("queue")).toArray();
		for(const QJsonValue& qv : queue)
		{
			const QJsonObject q = qv.toObject();
			const int pos = q.value(QStringLiteral("pos")).toInt(1);
			const QString name = q.value(QStringLiteral("name")).toString(QStringLiteral("Player"));
			const QString ps = q.value(QStringLiteral("playState")).toString();
			QString line = QStringLiteral("Queue #%1   %2").arg(pos).arg(name);
			if(!q.value(QStringLiteral("rttMs")).isNull() && q.value(QStringLiteral("rttMs")).isDouble())
			{
				line += QStringLiteral("   (%1ms)").arg(q.value(QStringLiteral("rttMs")).toInt());
			}
			if(pos == 1 && sessionActive)
				line += (ps == QLatin1String("observing") ? QStringLiteral("   NEXT · SPECTATING") : ps == QLatin1String("standby") ? QStringLiteral("   NEXT · STANDBY") : QStringLiteral("   NEXT UP"));
			else if(sessionActive && ps == QLatin1String("observing"))
				line += QStringLiteral("   SPECTATING");
			else if(sessionActive && ps == QLatin1String("standby"))
				line += QStringLiteral("   STANDBY");
			else
				line += QStringLiteral("   QUEUED");
			auto* item = new QListWidgetItem(line, m_playersList);
			item->setForeground(QColor(pos == 1 ? QStringLiteral("#e9d5ff") : QStringLiteral("#fde68a")));
		}
		m_playersList->show();
		return;
	}

	m_activeRoomHeader->setText(
	    QStringLiteral("Room: %1  •  %2/%3 players  •  %4  •  Dmg %5  •  %6s")
	        .arg(m_currentRoomId)
	        .arg(count)
	        .arg(maxP)
	        .arg(relay ? QStringLiteral("Relay") : QStringLiteral("Direct P2P"))
	        .arg(dmg)
	        .arg(timer));

	// Sync room settings combos if solo host
	if(isSoloHostInCurrentRoom())
	{
		m_updatingControls = true;
		m_maxPlayersSelect->setCurrentText(QString::number(maxP));
		m_damageSelect->setCurrentText(QString::number(dmg));
		m_timerSelect->setCurrentText(QString::number(timer));
		m_updatingControls = false;
	}

	m_playersList->clear();
	const QJsonArray players = activeRoom->value(QStringLiteral("players")).toArray();
	for(int i = 0; i < players.size(); ++i)
	{
		const QJsonObject p = players[i].toObject();
		const int slot = i + 1;
		const QString name = p.value(QStringLiteral("name")).toString(QStringLiteral("Player"));
		const bool ready = p.value(QStringLiteral("ready")).toBool(false);
		const bool isSelf = (m_selfSlot == slot);
		if(isSelf)
		{
			m_selfReady = ready;
		}

		QString pingStr;
		if(!relay && !isSelf && m_p2pBySlot.contains(QString::number(slot)))
		{
			const QJsonObject p2p = m_p2pBySlot.value(QString::number(slot)).toObject();
			const QString st = p2p.value(QStringLiteral("status")).toString();
			if(st == QLatin1String("ok") && !p2p.value(QStringLiteral("rttMs")).isNull())
			{
				pingStr = QStringLiteral("P2P %1ms").arg(p2p.value(QStringLiteral("rttMs")).toInt());
			}
			else if(st == QLatin1String("unreachable"))
			{
				pingStr = QStringLiteral("P2P UNREACHABLE");
			}
			else
			{
				pingStr = QStringLiteral("P2P probing...");
			}
		}
		else if(!p.value(QStringLiteral("rttMs")).isNull() && p.value(QStringLiteral("rttMs")).isDouble())
		{
			pingStr = QStringLiteral("%1ms").arg(p.value(QStringLiteral("rttMs")).toInt());
		}

		QString line = QStringLiteral("P%1   %2").arg(slot).arg(name);
		if(isSelf) line += QStringLiteral("  (you)");
		if(!pingStr.isEmpty()) line += QStringLiteral("   [%1]").arg(pingStr);
		line += ready ? QStringLiteral("   ✓ READY") : QStringLiteral("   ...");

		auto* item = new QListWidgetItem(line, m_playersList);
		if(ready)
		{
			item->setForeground(QColor(QStringLiteral("#86efac")));
		}
		else if(pingStr.contains(QStringLiteral("UNREACHABLE")))
		{
			item->setForeground(QColor(QStringLiteral("#fca5a5")));
		}
	}
	m_playersList->show();
}

QString LobbyWidget::sanitizeDelaySteps(const QJsonValue& raw)
{
	if(!raw.isString()) return QString();
	const QString s = raw.toString().trimmed();
	if(s.isEmpty() || s.size() > 128) return QString();
	static const QRegularExpression re(QStringLiteral("^\\d+:\\d+(,\\d+:\\d+)*$"));
	return re.match(s).hasMatch() ? s : QString();
}

void LobbyWidget::handleLaunchGame(const QJsonObject& data)
{
	// Release P2P probe UDP socket immediately so Play! can bind UDP 12460.
	m_p2pProber->stop();

	const int slot = data.value(QStringLiteral("slot")).toInt(1);
	const int roomSize = data.value(QStringLiteral("maxPlayers")).toInt(2);
	const QString gameId = data.value(QStringLiteral("game")).toString(m_connectedGame.isEmpty() ? QStringLiteral("gundzaft2") : m_connectedGame);
	const int damageLevel = data.value(QStringLiteral("damageLevel")).toInt(2);
	const int timer = data.value(QStringLiteral("timer")).toInt(180);
	const QString targets = data.value(QStringLiteral("targets")).toString().trimmed();
	const QString expectedHash = data.value(QStringLiteral("romHash")).toString().trimmed();

	if(!LobbyRomUtils::IsSupportedGame(gameId))
	{
		QMessageBox::critical(this, QStringLiteral("Launch Failed"), QStringLiteral("Unsupported game: %1").arg(gameId));
		return;
	}

	// Validate comma-separated target list
	if(targets.isEmpty())
	{
		QMessageBox::critical(this, QStringLiteral("Launch Failed"), QStringLiteral("Missing peer target addresses."));
		return;
	}
	for(const QString& entry : targets.split(','))
	{
		if(!LobbyP2PProber::isValidIpOrIpPort(entry))
		{
			QMessageBox::critical(this, QStringLiteral("Launch Failed"), QStringLiteral("Invalid peer address: %1").arg(entry));
			return;
		}
	}

	const QStringList missing = LobbyRomUtils::GetMissingRomFiles(gameId);
	if(!missing.isEmpty())
	{
		QMessageBox::critical(this, QStringLiteral("Launch Failed"),
		                      QStringLiteral("Missing required files for %1:\n- %2").arg(gameId, missing.join(QStringLiteral("\n- "))));
		return;
	}

	if(LobbyRomUtils::UsesRomHash(gameId) && !expectedHash.isEmpty())
	{
		QString hashErr;
		const QString actualHash = LobbyRomUtils::ComputeRomHash(gameId, &hashErr);
		if(actualHash != expectedHash)
		{
			QMessageBox::critical(this, QStringLiteral("ROM Mismatch"),
			                      QStringLiteral("Room uses ROM hash %1, but yours is %2.").arg(expectedHash, actualHash.isEmpty() ? QStringLiteral("unknown") : actualHash));
			return;
		}
	}

	QString backupErr;
	if(!LobbyRomUtils::WritePatchedBackupRam(slot, roomSize, gameId, damageLevel, timer, &backupErr))
	{
		QMessageBox::critical(this, QStringLiteral("Launch Failed"),
		                      QStringLiteral("Failed to write patched backupram: %1").arg(backupErr));
		return;
	}

	const int lockstepDelay = qBound(0, data.value(QStringLiteral("lockstepDelay")).toInt(0), 24);
	auto& cfg = CAppConfig::GetInstance();
	cfg.RegisterPreferenceString(PREF_PS2_ARCADE_ETHERNET_TARGET, "");
	cfg.SetPreferenceString(PREF_PS2_ARCADE_ETHERNET_TARGET, targets.toUtf8().constData());
	cfg.RegisterPreferenceBoolean(PREF_PS2_ARCADE_ETHERNET_STANDBY, false);
	cfg.SetPreferenceBoolean(PREF_PS2_ARCADE_ETHERNET_STANDBY, false);
	cfg.RegisterPreferenceInteger(PREF_PS2_ARCADE_LOBBY_CTRL_PORT, 0);
	cfg.SetPreferenceInteger(PREF_PS2_ARCADE_LOBBY_CTRL_PORT, 0);
	cfg.RegisterPreferenceString(PREF_PS2_ARCADE_LOBBY_CTRL_TOKEN, "");
	cfg.SetPreferenceString(PREF_PS2_ARCADE_LOBBY_CTRL_TOKEN, "");
	cfg.RegisterPreferenceInteger(PREF_PS2_ARCADE_LOCKSTEP_DELAY, 0);
	cfg.SetPreferenceInteger(PREF_PS2_ARCADE_LOCKSTEP_DELAY, lockstepDelay);
	if(data.contains(QStringLiteral("rollbackFrames")) && !data.value(QStringLiteral("rollbackFrames")).isNull())
	{
		const int rb = qBound(0, data.value(QStringLiteral("rollbackFrames")).toInt(0), 8);
		cfg.RegisterPreferenceInteger(PREF_PS2_ARCADE_ROLLBACK_FRAMES, 0);
		cfg.SetPreferenceInteger(PREF_PS2_ARCADE_ROLLBACK_FRAMES, rb);
	}
	const QString delaySteps = sanitizeDelaySteps(data.value(QStringLiteral("delaySteps")));
	if(!delaySteps.isEmpty())
	{
		cfg.RegisterPreferenceString(PREF_PS2_ARCADE_LOCKSTEP_STEPS, "");
		cfg.SetPreferenceString(PREF_PS2_ARCADE_LOCKSTEP_STEPS, delaySteps.toUtf8().constData());
	}
	cfg.Save();

	m_statusText->setText(QStringLiteral("Launching %1 (D%2/%3s) as P%4 -> %5")
	                          .arg(gameId)
	                          .arg(damageLevel)
	                          .arg(timer)
	                          .arg(slot)
	                          .arg(targets));

	emit launchArcadeRequested(gameId);
}

void LobbyWidget::ensureQueueCtrlSocket()
{
	if(m_queueCtrlSocket) return;
	m_queueCtrlSocket = new QUdpSocket(this);
	if(m_queueCtrlSocket->bind(QHostAddress::LocalHost, 0))
	{
		m_queueCtrlPort = m_queueCtrlSocket->localPort();
		const quint64 r1 = QRandomGenerator::global()->generate64();
		m_queueCtrlToken = QStringLiteral("%1").arg(r1, 16, 16, QLatin1Char('0'));
		connect(m_queueCtrlSocket, &QUdpSocket::readyRead, this, &LobbyWidget::onQueueCtrlReadyRead);
	}
}

void LobbyWidget::stopQueueCtrlSocket()
{
	if(m_queueCtrlSocket)
	{
		m_queueCtrlSocket->close();
		m_queueCtrlSocket->deleteLater();
		m_queueCtrlSocket = nullptr;
	}
	m_queueCtrlPort = 0;
	m_queueCtrlToken.clear();
	m_queueCtrlPeerPort = 0;
	m_queueCurrentMode.clear();
	m_queueCurrentGame.clear();
	m_queueSenderId = 0;
	m_queueSnapArmed = false;
	m_queueSnapUploadPath.clear();
	m_queueSnapSocketId.clear();
	m_pendingSpectateCmd.clear();
	m_lastQueueAssign = QJsonObject();
}

bool LobbyWidget::sendQueueCtrlCmd(const QString& cmd)
{
	if(!m_queueCtrlSocket || m_queueCtrlPeerPort == 0 || m_queueCtrlToken.isEmpty()) return false;
	const QByteArray payload = (m_queueCtrlToken + QLatin1Char(' ') + cmd).toUtf8();
	return m_queueCtrlSocket->writeDatagram(payload, QHostAddress::LocalHost, m_queueCtrlPeerPort) == payload.size();
}

void LobbyWidget::onQueueCtrlReadyRead()
{
	if(!m_queueCtrlSocket) return;
	while(m_queueCtrlSocket->hasPendingDatagrams())
	{
		QByteArray buf;
		buf.resize(static_cast<int>(m_queueCtrlSocket->pendingDatagramSize()));
		QHostAddress sender;
		quint16 senderPort = 0;
		m_queueCtrlSocket->readDatagram(buf.data(), buf.size(), &sender, &senderPort);
		if(!sender.isLoopback()) continue;
		const QString text = QString::fromUtf8(buf).trimmed();
		const int sp = text.indexOf(QLatin1Char(' '));
		if(sp <= 0 || text.left(sp) != m_queueCtrlToken) continue;
		m_queueCtrlPeerPort = senderPort;
		handleQueueCtrlEvent(text.mid(sp + 1));
	}
}

void LobbyWidget::handleQueueCtrlEvent(const QString& ev)
{
	const QStringList tokens = ev.split(QLatin1Char(' '), Qt::SkipEmptyParts);
	if(tokens.isEmpty()) return;
	const QString& kind = tokens[0];
	QMap<QString, QString> kv;
	for(int i = 1; i < tokens.size(); ++i)
	{
		const int eq = tokens[i].indexOf(QLatin1Char('='));
		if(eq > 0) kv.insert(tokens[i].left(eq), tokens[i].mid(eq + 1));
	}
	bool okHex = false;
	const quint32 sid = kv.contains(QStringLiteral("senderId")) ? kv.value(QStringLiteral("senderId")).toUInt(&okHex, 16) : 0;
	if(okHex && sid > 0) m_queueSenderId = sid;

	auto emitState = [this, sid](const QString& st) {
		if(m_socket->isConnected() && !m_currentRoomId.isEmpty())
		{
			QJsonObject p;
			p.insert(QStringLiteral("state"), st);
			p.insert(QStringLiteral("senderId"), static_cast<qint64>(sid));
			m_socket->emitEvent(QStringLiteral("queue_client_state"), p);
		}
	};

	if(kind == QLatin1String("HELLO"))
	{
		emitState(QStringLiteral("booting"));
		if(m_queueSnapArmed) sendQueueCtrlCmd(QStringLiteral("SNAP_ARM 1"));
	}
	else if(kind == QLatin1String("ATTRACT_READY"))
	{
		const bool isSb = (kv.value(QStringLiteral("standby")) == QLatin1String("1"));
		emitState(isSb ? QStringLiteral("standby") : QStringLiteral("active"));
		if(isSb)
		{
			m_statusText->setText(QStringLiteral("Standby Ready — waiting to spectate or play"));
			if(!m_pendingSpectateCmd.isEmpty())
			{
				const QString cmd = m_pendingSpectateCmd;
				m_pendingSpectateCmd.clear();
				sendQueueCtrlCmd(cmd);
			}
		}
		else if(m_queueSnapArmed) sendQueueCtrlCmd(QStringLiteral("SNAP_ARM 1"));
	}
	else if(kind == QLatin1String("ACTIVE"))
	{
		m_pendingSpectateCmd.clear();
		emitState(QStringLiteral("active"));
		m_statusText->setText(QStringLiteral("Active in Cab %1 — press Start to challenge!").arg(kv.value(QStringLiteral("slot"), QStringLiteral("?"))));
		if(m_queueSnapArmed) sendQueueCtrlCmd(QStringLiteral("SNAP_ARM 1"));
	}
	else if(kind == QLatin1String("STANDBY_READY"))
	{
		emitState(QStringLiteral("standby"));
		m_statusText->setText(QStringLiteral("Standby Ready — waiting to spectate or play"));
		if(!m_pendingSpectateCmd.isEmpty())
		{
			const QString cmd = m_pendingSpectateCmd;
			m_pendingSpectateCmd.clear();
			sendQueueCtrlCmd(cmd);
		}
	}
	else if(kind == QLatin1String("SPECTATING"))
	{
		emitState(QStringLiteral("observing"));
		m_statusText->setText(QStringLiteral("Spectating live match (P%1 view — Left/Right to switch)").arg(kv.value(QStringLiteral("cab"), QStringLiteral("1"))));
	}
	else if(kind == QLatin1String("SPECTATE_POV"))
	{
		m_statusText->setText(QStringLiteral("Spectating live match (P%1 view — Left/Right to switch)").arg(kv.value(QStringLiteral("slot"), QStringLiteral("1"))));
	}
	else if(kind == QLatin1String("SNAP_READY"))
	{
		const int pIdx = ev.indexOf(QLatin1String(" path="));
		const QString localPath = (pIdx >= 0) ? ev.mid(pIdx + 6).trimmed() : QString();
		if(!localPath.isEmpty())
		{
			uploadQueueSnapshot(localPath, kv);
		}
	}
	else if(kind == QLatin1String("MATCH_END"))
	{
		const QString res = kv.value(QStringLiteral("result"));
		if((res == QLatin1String("WIN") || res == QLatin1String("LOSS")) && m_socket->isConnected() && !m_currentRoomId.isEmpty())
		{
			QJsonObject p;
			p.insert(QStringLiteral("result"), res);
			p.insert(QStringLiteral("senderId"), static_cast<qint64>(sid));
			m_socket->emitEvent(QStringLiteral("match_result"), p);
		}
	}
	else if((kind == QLatin1String("STANDBY_RELOAD_NEEDED") || kind == QLatin1String("ACTIVATE_RELOAD_NEEDED")) && !m_lastQueueAssign.isEmpty())
	{
		m_queueCtrlPeerPort = 0;
		handleQueueAssign(m_lastQueueAssign);
	}
}

void LobbyWidget::handleQueueAssign(const QJsonObject& data)
{
	m_p2pProber->stop();
	const QString mode = (data.value(QStringLiteral("mode")).toString() == QLatin1String("standby")) ? QStringLiteral("standby") : QStringLiteral("active");
	const int slot = data.value(QStringLiteral("slot")).toInt(1);
	const int roomSize = data.value(QStringLiteral("maxPlayers")).toInt(4);
	const QString gameId = data.value(QStringLiteral("game")).toString(m_connectedGame.isEmpty() ? QStringLiteral("gundzaft2") : m_connectedGame);
	const int damageLevel = data.value(QStringLiteral("damageLevel")).toInt(2);
	const int timer = data.value(QStringLiteral("timer")).toInt(180);
	const QString targets = data.value(QStringLiteral("targets")).toString().trimmed();
	const int lockstepDelay = qBound(0, data.value(QStringLiteral("lockstepDelay")).toInt(0), 24);
	const int rb = (data.contains(QStringLiteral("rollbackFrames")) && !data.value(QStringLiteral("rollbackFrames")).isNull())
	                   ? qBound(0, data.value(QStringLiteral("rollbackFrames")).toInt(0), 8)
	                   : -1;
	const QString delaySteps = sanitizeDelaySteps(data.value(QStringLiteral("delaySteps")));

	m_lastQueueAssign = data;
	ensureQueueCtrlSocket();

	const bool forceRelaunch = data.value(QStringLiteral("relaunch")).toBool(false);
	if(!forceRelaunch && m_queueCtrlPeerPort != 0 && gameId == m_queueCurrentGame)
	{
		if(mode == QLatin1String("active"))
		{
			if(m_queueCurrentMode == QLatin1String("active") && m_queueCurrentSlot == slot) return;
			const QString tArg = targets.isEmpty() ? QStringLiteral("-") : targets;
			const QString sArg = delaySteps.isEmpty() ? QStringLiteral("-") : delaySteps;
			const QString cmd = QStringLiteral("ACTIVATE %1 %2 %3 %4 %5 %6").arg(slot).arg(roomSize).arg(lockstepDelay).arg(rb).arg(tArg, sArg);
			if(sendQueueCtrlCmd(cmd))
			{
				m_queueCurrentMode = QStringLiteral("active");
				m_queueCurrentSlot = slot;
				m_statusText->setText(QStringLiteral("Your turn! Activating Cab %1...").arg(slot));
				return;
			}
		}
		else
		{
			if(m_queueCurrentMode == QLatin1String("standby")) return;
			if(sendQueueCtrlCmd(QStringLiteral("STANDBY")))
			{
				m_queueCurrentMode = QStringLiteral("standby");
				m_statusText->setText(QStringLiteral("Rotating to Standby Queue..."));
				return;
			}
		}
	}

	if(!targets.isEmpty())
	{
		for(const QString& entry : targets.split(','))
		{
			if(!LobbyP2PProber::isValidIpOrIpPort(entry))
			{
				QMessageBox::critical(this, QStringLiteral("Queue Launch Failed"), QStringLiteral("Invalid peer address: %1").arg(entry));
				return;
			}
		}
	}
	else if(mode != QLatin1String("standby"))
	{
		QMessageBox::critical(this, QStringLiteral("Queue Launch Failed"), QStringLiteral("Missing peer target addresses."));
		return;
	}

	QString backupErr;
	if(!LobbyRomUtils::WritePatchedBackupRam(slot, roomSize, gameId, damageLevel, timer, &backupErr))
	{
		QMessageBox::critical(this, QStringLiteral("Queue Launch Failed"), QStringLiteral("Failed to write patched backupram: %1").arg(backupErr));
		return;
	}

	auto& cfg = CAppConfig::GetInstance();
	cfg.RegisterPreferenceString(PREF_PS2_ARCADE_ETHERNET_TARGET, "");
	cfg.SetPreferenceString(PREF_PS2_ARCADE_ETHERNET_TARGET, targets.toUtf8().constData());
	cfg.RegisterPreferenceBoolean(PREF_PS2_ARCADE_ETHERNET_STANDBY, false);
	cfg.SetPreferenceBoolean(PREF_PS2_ARCADE_ETHERNET_STANDBY, mode == QLatin1String("standby"));
	cfg.RegisterPreferenceInteger(PREF_PS2_ARCADE_LOBBY_CTRL_PORT, 0);
	cfg.SetPreferenceInteger(PREF_PS2_ARCADE_LOBBY_CTRL_PORT, m_queueCtrlPort);
	cfg.RegisterPreferenceString(PREF_PS2_ARCADE_LOBBY_CTRL_TOKEN, "");
	cfg.SetPreferenceString(PREF_PS2_ARCADE_LOBBY_CTRL_TOKEN, m_queueCtrlToken.toUtf8().constData());
	cfg.RegisterPreferenceInteger(PREF_PS2_ARCADE_LOCKSTEP_DELAY, 0);
	cfg.SetPreferenceInteger(PREF_PS2_ARCADE_LOCKSTEP_DELAY, lockstepDelay);
	if(rb >= 0)
	{
		cfg.RegisterPreferenceInteger(PREF_PS2_ARCADE_ROLLBACK_FRAMES, 0);
		cfg.SetPreferenceInteger(PREF_PS2_ARCADE_ROLLBACK_FRAMES, rb);
	}
	if(!delaySteps.isEmpty())
	{
		cfg.RegisterPreferenceString(PREF_PS2_ARCADE_LOCKSTEP_STEPS, "");
		cfg.SetPreferenceString(PREF_PS2_ARCADE_LOCKSTEP_STEPS, delaySteps.toUtf8().constData());
	}
	cfg.Save();

	m_queueCurrentMode = mode;
	m_queueCurrentSlot = slot;
	m_queueCurrentGame = gameId;
	m_queueCtrlPeerPort = 0;
	m_pendingSpectateCmd.clear();
	m_statusText->setText(mode == QLatin1String("standby")
	                          ? QStringLiteral("Pre-booting %1 in Standby (Queue)...").arg(gameId)
	                          : QStringLiteral("Launching %1 as Cab %2 -> %3").arg(gameId).arg(slot).arg(targets));

	emit launchArcadeRequested(gameId);
}

void LobbyWidget::uploadQueueSnapshot(const QString& localPath, const QMap<QString, QString>& kv)
{
	const QString sockId = !m_queueSnapSocketId.isEmpty() ? m_queueSnapSocketId : m_socket->socketId();
	if(m_queueSnapUploadPath.isEmpty() || sockId.isEmpty()) return;
	QFile f(localPath);
	if(!f.open(QIODevice::ReadOnly)) return;
	const QByteArray bytes = f.readAll();
	f.close();
	QFile::remove(localPath);
	if(bytes.isEmpty()) return;

	if(!m_snapNam) m_snapNam = new QNetworkAccessManager(this);
	QString base = QString::fromUtf8(LOBBY_SERVER_URL).trimmed();
	while(base.endsWith(QLatin1Char('/'))) base.chop(1);
	QUrl url(base + m_queueSnapUploadPath);
	QUrlQuery q;
	q.addQueryItem(QStringLiteral("slot"), kv.value(QStringLiteral("slot"), QStringLiteral("0")));
	q.addQueryItem(QStringLiteral("cab"), kv.value(QStringLiteral("cab"), QStringLiteral("1")));
	q.addQueryItem(QStringLiteral("prod"), kv.value(QStringLiteral("prod"), QStringLiteral("0")));
	for(int i = 0; i < 4; ++i)
	{
		q.addQueryItem(QStringLiteral("fed%1").arg(i), kv.value(QStringLiteral("fed%1").arg(i), QStringLiteral("0")));
	}
	url.setQuery(q);

	QNetworkRequest req(url);
	req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
	req.setRawHeader("X-Lobby-Token", QByteArray(LOBBY_SECRET));
	req.setRawHeader("X-Socket-Id", sockId.toUtf8());
	QNetworkReply* reply = m_snapNam->put(req, bytes);
	connect(reply, &QNetworkReply::finished, reply, &QNetworkReply::deleteLater);
}

void LobbyWidget::downloadAndSpectateSnapshot(const QJsonObject& data)
{
	const QString rel = data.value(QStringLiteral("snapPath")).toString();
	const QString srvSid = data.value(QStringLiteral("socketId")).toString();
	const QString sockId = !srvSid.isEmpty() ? srvSid : m_socket->socketId();
	if(rel.isEmpty() || sockId.isEmpty()) return;
	if(!m_snapNam) m_snapNam = new QNetworkAccessManager(this);

	QString base = QString::fromUtf8(LOBBY_SERVER_URL).trimmed();
	while(base.endsWith(QLatin1Char('/'))) base.chop(1);
	QNetworkRequest req(QUrl(base + rel));
	req.setRawHeader("X-Lobby-Token", QByteArray(LOBBY_SECRET));
	req.setRawHeader("X-Socket-Id", sockId.toUtf8());
	QNetworkReply* reply = m_snapNam->get(req);
	connect(reply, &QNetworkReply::finished, this, [this, reply, data]() {
		const QByteArray blob = reply->readAll();
		const auto err = reply->error();
		reply->deleteLater();
		if(err != QNetworkReply::NoError || blob.isEmpty()) return;

		const QString outPath = QDir::temp().filePath(QStringLiteral("gsd_spec_snap.st"));
		QFile f(outPath);
		if(!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
		f.write(blob);
		f.close();

		const int shadowSlot = data.value(QStringLiteral("shadowSlot")).toInt(0);
		const int shadowCab = data.value(QStringLiteral("shadowCab")).toInt(0);
		const int snapProd = data.value(QStringLiteral("snapProd")).toInt(0);
		const QJsonArray fedArr = data.value(QStringLiteral("snapFed")).toArray();
		const int f0 = fedArr.size() > 0 ? fedArr[0].toInt(0) : 0;
		const int f1 = fedArr.size() > 1 ? fedArr[1].toInt(0) : 0;
		const int f2 = fedArr.size() > 2 ? fedArr[2].toInt(0) : 0;
		const int f3 = fedArr.size() > 3 ? fedArr[3].toInt(0) : 0;
		const QString cmd = QStringLiteral("SPECTATE_LOAD %1 %2 %3 %4 %5 %6 %7 %8")
		                        .arg(shadowSlot).arg(shadowCab).arg(snapProd)
		                        .arg(f0).arg(f1).arg(f2).arg(f3).arg(outPath);
		if(!sendQueueCtrlCmd(cmd))
		{
			m_pendingSpectateCmd = cmd;
		}
	});
}
