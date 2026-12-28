#include "LobbyRomUtils.h"

#include "AppConfig.h"
#include "PS2VM_Preferences.h"
#include "PathUtils.h"
#include "StdStreamUtils.h"
#include "zip/ZipArchiveReader.h"

#include <QCryptographicHash>
#include <QFile>
#include <algorithm>
#include <cstring>

namespace
{
	static constexpr const char* DONGLE_FILENAME = "gsd1vera.ic002";
	static constexpr const char* CHD_FILENAME = "gsd1dvd0.chd";

	static constexpr int BACKUPRAM_DAMAGE_OFFSET = 0x160C;
	static constexpr int BACKUPRAM_TIMER_OFFSET = 0x1610;
	static constexpr int BACKUPRAM_CABINET_ID_OFFSET = 0x1618;
	static constexpr int BACKUPRAM_CONN_NUM_OFFSET = 0x161C;

	uint32_t ReadBE32(const uint8_t* p)
	{
		return (static_cast<uint32_t>(p[0]) << 24) |
		       (static_cast<uint32_t>(p[1]) << 16) |
		       (static_cast<uint32_t>(p[2]) << 8) |
		       static_cast<uint32_t>(p[3]);
	}

	bool AnyNonZero(const QByteArray& bytes)
	{
		for(char c : bytes)
		{
			if(c != 0) return true;
		}
		return false;
	}

	QByteArray ReadChdDigest(const fs::path& chdPath, QString* errorOut)
	{
		auto stream = Framework::CreateInputStdStream(chdPath.native());
		uint8_t header[124] = {};
		const uint64_t total = stream.Read(header, sizeof(header));
		if(total < 16 || std::memcmp(header, "MComprHD", 8) != 0)
		{
			if(errorOut) *errorOut = QStringLiteral("Invalid CHD header");
			return {};
		}

		const uint32_t length = ReadBE32(header + 8);
		const uint32_t version = ReadBE32(header + 12);
		uint32_t expectedLen = 0;
		switch(version)
		{
		case 1: expectedLen = 76; break;
		case 2: expectedLen = 80; break;
		case 3: expectedLen = 120; break;
		case 4: expectedLen = 108; break;
		case 5: expectedLen = 124; break;
		default:
			if(errorOut) *errorOut = QStringLiteral("Unsupported CHD header version: v%1").arg(version);
			return {};
		}
		if(length != expectedLen || total < length)
		{
			if(errorOut) *errorOut = QStringLiteral("Truncated or invalid CHD header (v%1, len=%2)").arg(version).arg(length);
			return {};
		}

		QByteArray digest;
		if(version == 5)
		{
			digest = QByteArray(reinterpret_cast<const char*>(header + 64), 20);
			if(!AnyNonZero(digest)) digest = QByteArray(reinterpret_cast<const char*>(header + 84), 20);
		}
		else if(version == 4)
		{
			digest = QByteArray(reinterpret_cast<const char*>(header + 88), 20);
			if(!AnyNonZero(digest)) digest = QByteArray(reinterpret_cast<const char*>(header + 48), 20);
		}
		else if(version == 3)
		{
			digest = QByteArray(reinterpret_cast<const char*>(header + 80), 20);
		}
		else
		{
			digest = QByteArray(reinterpret_cast<const char*>(header + 44), 16);
		}

		if(!AnyNonZero(digest))
		{
			if(errorOut) *errorOut = QStringLiteral("CHD header contains an empty checksum");
			return {};
		}
		return digest;
	}

	QByteArray ReadDongleDigest(const fs::path& zipPath, QString* errorOut)
	{
		auto stream = Framework::CreateInputStdStream(zipPath.native());
		Framework::CZipArchiveReader archive(stream);
		for(const auto& [entryName, _hdr] : archive.GetFileHeaders())
		{
			QString normalized = QString::fromStdString(entryName).replace('\\', '/');
			const int slash = normalized.lastIndexOf('/');
			const QString base = (slash >= 0 ? normalized.mid(slash + 1) : normalized).toLower();
			if(base == QLatin1String(DONGLE_FILENAME))
			{
				auto entryStream = archive.BeginReadFile(entryName.c_str());
				QCryptographicHash hash(QCryptographicHash::Sha256);
				char buf[65536];
				while(true)
				{
					const uint64_t n = entryStream->Read(buf, sizeof(buf));
					if(n == 0) break;
					hash.addData(QByteArrayView(buf, static_cast<qsizetype>(n)));
				}
				return hash.result();
			}
		}
		if(errorOut) *errorOut = QStringLiteral("Missing %1 inside ROM archive").arg(QString::fromLatin1(DONGLE_FILENAME));
		return {};
	}
}

namespace LobbyRomUtils
{
	const QStringList& SupportedGames()
	{
		static const QStringList games = {
			QStringLiteral("gundzaft2"),
			QStringLiteral("gundzaft2p"),
			QStringLiteral("gundzaft2pf"),
		};
		return games;
	}

	bool IsSupportedGame(const QString& gameId)
	{
		return SupportedGames().contains(gameId);
	}

	bool UsesRomHash(const QString& gameId)
	{
		return IsSupportedGame(gameId);
	}

	fs::path GetArcadeRomsDir()
	{
		auto dir = CAppConfig::GetInstance().GetPreferencePath(PREF_PS2_ARCADEROMS_DIRECTORY);
		if(dir.empty())
		{
			dir = CAppConfig::GetInstance().GetBasePath() / "arcaderoms";
		}
		return dir;
	}

	fs::path FindDongleZipPath(const QString& gameId)
	{
		const fs::path candidate = GetArcadeRomsDir() / (gameId.toStdString() + ".zip");
		std::error_code ec;
		if(fs::is_regular_file(candidate, ec))
		{
			return candidate;
		}
		return {};
	}

	fs::path FindChdPath(const QString& gameId)
	{
		const fs::path romsDir = GetArcadeRomsDir();
		std::error_code ec;
		const fs::path nested = romsDir / gameId.toStdString() / CHD_FILENAME;
		if(fs::is_regular_file(nested, ec))
		{
			return nested;
		}
		const fs::path flat = romsDir / CHD_FILENAME;
		if(fs::is_regular_file(flat, ec))
		{
			return flat;
		}
		return {};
	}

	QStringList GetMissingRomFiles(const QString& gameId)
	{
		QStringList missing;
		if(!IsSupportedGame(gameId))
		{
			missing.append(gameId);
			return missing;
		}
		if(FindDongleZipPath(gameId).empty())
		{
			missing.append(gameId + QStringLiteral(".zip"));
		}
		if(FindChdPath(gameId).empty())
		{
			missing.append(gameId + QStringLiteral("/") + QString::fromLatin1(CHD_FILENAME));
		}
		return missing;
	}

	QString ComputeRomHash(const QString& gameId, QString* errorOut)
	{
		try
		{
			if(!IsSupportedGame(gameId))
			{
				if(errorOut) *errorOut = QStringLiteral("Unsupported game: %1").arg(gameId);
				return {};
			}
			const fs::path zipPath = FindDongleZipPath(gameId);
			const fs::path chdPath = FindChdPath(gameId);
			if(zipPath.empty() || chdPath.empty())
			{
				if(errorOut) *errorOut = QStringLiteral("Missing ROM files for %1").arg(gameId);
				return {};
			}

			const QByteArray chdDigest = ReadChdDigest(chdPath, errorOut);
			if(chdDigest.isEmpty()) return {};
			const QByteArray dongleDigest = ReadDongleDigest(zipPath, errorOut);
			if(dongleDigest.isEmpty()) return {};

			QCryptographicHash combined(QCryptographicHash::Sha256);
			combined.addData(QByteArrayView("chd:", 4));
			combined.addData(chdDigest);
			combined.addData(QByteArrayView("|dongle:", 8));
			combined.addData(dongleDigest);

			return QString::fromLatin1(combined.result().toHex().left(8));
		}
		catch(const std::exception& e)
		{
			if(errorOut) *errorOut = QString::fromUtf8(e.what());
			return {};
		}
	}

	bool WritePatchedBackupRam(int slot, int roomSize, const QString& gameId, int damageLevel, int timer, QString* errorOut)
	{
		if(!IsSupportedGame(gameId))
		{
			if(errorOut) *errorOut = QStringLiteral("Unsupported game: %1").arg(gameId);
			return false;
		}
		if(roomSize < 1 || roomSize > 4 || slot < 1 || slot > roomSize || damageLevel < 1 || damageLevel > 4)
		{
			if(errorOut) *errorOut = QStringLiteral("Invalid room/slot/damage parameters");
			return false;
		}

		int timerByte = -1;
		switch(timer)
		{
		case 120: timerByte = 0; break;
		case 150: timerByte = 1; break;
		case 180: timerByte = 2; break;
		case 210: timerByte = 3; break;
		default:
			if(errorOut) *errorOut = QStringLiteral("Invalid timer value: %1").arg(timer);
			return false;
		}

		QFile resFile(QStringLiteral(":/lobby/backupram/gundzaft2.backupram"));
		if(!resFile.open(QIODevice::ReadOnly))
		{
			if(errorOut) *errorOut = QStringLiteral("Embedded backupram template not found");
			return false;
		}
		QByteArray data = resFile.readAll();
		const int maxOffset = std::max({BACKUPRAM_DAMAGE_OFFSET, BACKUPRAM_TIMER_OFFSET, BACKUPRAM_CABINET_ID_OFFSET, BACKUPRAM_CONN_NUM_OFFSET});
		if(data.size() <= maxOffset)
		{
			if(errorOut) *errorOut = QStringLiteral("Invalid embedded backupram size (%1 bytes)").arg(data.size());
			return false;
		}

		data[BACKUPRAM_DAMAGE_OFFSET] = static_cast<char>(damageLevel - 1);
		data[BACKUPRAM_TIMER_OFFSET] = static_cast<char>(timerByte);
		data[BACKUPRAM_CABINET_ID_OFFSET] = static_cast<char>(slot - 1);
		data[BACKUPRAM_CONN_NUM_OFFSET] = static_cast<char>(roomSize - 1);

		const fs::path savesDir = CAppConfig::GetInstance().GetBasePath() / "arcadesaves";
		Framework::PathUtils::EnsurePathExists(savesDir);
		const fs::path destPath = savesDir / (gameId.toStdString() + ".backupram");

		try
		{
			auto outStream = Framework::CreateOutputStdStream(destPath.native());
			outStream.Write(data.constData(), static_cast<uint64_t>(data.size()));
			return true;
		}
		catch(const std::exception& e)
		{
			if(errorOut) *errorOut = QString::fromUtf8(e.what());
			return false;
		}
	}
}
