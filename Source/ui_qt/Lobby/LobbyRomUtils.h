#pragma once

#include "filesystem_def.h"
#include <QString>
#include <QStringList>

namespace LobbyRomUtils
{
	const QStringList& SupportedGames();
	bool IsSupportedGame(const QString& gameId);
	bool UsesRomHash(const QString& gameId);

	fs::path GetArcadeRomsDir();
	fs::path FindDongleZipPath(const QString& gameId);
	fs::path FindChdPath(const QString& gameId);
	QStringList GetMissingRomFiles(const QString& gameId);

	QString ComputeRomHash(const QString& gameId, QString* errorOut = nullptr);
	bool WritePatchedBackupRam(int slot, int roomSize, const QString& gameId, int damageLevel, int timer, QString* errorOut = nullptr);
}
