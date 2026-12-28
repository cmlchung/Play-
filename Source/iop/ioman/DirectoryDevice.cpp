#include <atomic>
#include <cassert>
#include <cstring>
#include "DirectoryDevice.h"
#include "../Iop_PathUtils.h"
#include "PathDirectoryIterator.h"
#include "StdStream.h"
#include "string_cast.h"

using namespace Iop::Ioman;

namespace
{
	std::atomic<bool> g_directoryDeviceReadOnly{false};

	bool HasUnsafeGuestPathSyntax(const char* devicePath)
	{
		if(!devicePath) return true;
		//Reject Windows drive letters / NTFS alternate data streams
		if(std::strchr(devicePath, ':') != nullptr) return true;
		//Reject any ".." path component upfront
		const char* p = devicePath;
		while(*p != '\0')
		{
			while(*p == '/' || *p == '\\') ++p;
			const char* start = p;
			while(*p != '\0' && *p != '/' && *p != '\\') ++p;
			if((p - start) == 2 && start[0] == '.' && start[1] == '.')
			{
				return true;
			}
		}
		return false;
	}
}

void CDirectoryDevice::SetGlobalReadOnly(bool readOnly)
{
	g_directoryDeviceReadOnly.store(readOnly, std::memory_order_release);
}

bool CDirectoryDevice::IsGlobalReadOnly()
{
	return g_directoryDeviceReadOnly.load(std::memory_order_acquire);
}

template <typename StringType>
Framework::CStdStream* CreateStdStream(const StringType&, const char*);

template <>
Framework::CStdStream* CreateStdStream(const std::string& path, const char* mode)
{
	return new Framework::CStdStream(path.c_str(), mode);
}

template <>
Framework::CStdStream* CreateStdStream(const std::wstring& path, const char* mode)
{
	auto cvtMode = string_cast<std::wstring>(mode);
	return new Framework::CStdStream(path.c_str(), cvtMode.c_str());
}

Framework::CStream* CDirectoryDevice::GetFile(uint32 accessType, const char* devicePath)
{
	if(IsGlobalReadOnly())
	{
		return nullptr;
	}
	auto basePath = GetBasePath();
	if(basePath.empty() || HasUnsafeGuestPathSyntax(devicePath))
	{
		return nullptr;
	}
	auto path = Iop::PathUtils::MakeHostPath(basePath, devicePath);
	if(!Iop::PathUtils::IsInsideBasePath(basePath, path))
	{
		return nullptr;
	}

	//Get rid of unwanted flags
	//Used by Midnight Club 3
	accessType &= ~OPEN_FLAG_NOWAIT;

	const char* mode = nullptr;
	switch(accessType)
	{
	default:
		assert(0);
		[[fallthrough]];
	case 0:
	case OPEN_FLAG_RDONLY:
		mode = "rb";
		break;
	case(OPEN_FLAG_WRONLY | OPEN_FLAG_CREAT):
	case(OPEN_FLAG_WRONLY | OPEN_FLAG_CREAT | OPEN_FLAG_TRUNC):
		mode = "wb";
		break;
	case OPEN_FLAG_WRONLY:
	case OPEN_FLAG_RDWR:
		mode = "r+b";
		break;
	case(OPEN_FLAG_RDWR | OPEN_FLAG_CREAT):
	case(OPEN_FLAG_RDWR | OPEN_FLAG_CREAT | OPEN_FLAG_TRUNC):
		mode = "w+b";
		break;
	}

	try
	{
		return CreateStdStream(path.native(), mode);
	}
	catch(...)
	{
		return nullptr;
	}
}

DirectoryIteratorPtr CDirectoryDevice::GetDirectory(const char* devicePath)
{
	if(IsGlobalReadOnly())
	{
		throw std::runtime_error("Read-only mode.");
	}
	auto basePath = GetBasePath();
	if(basePath.empty() || HasUnsafeGuestPathSyntax(devicePath))
	{
		throw std::runtime_error("Access denied.");
	}
	auto path = Iop::PathUtils::MakeHostPath(basePath, devicePath);
	if(!Iop::PathUtils::IsInsideBasePath(basePath, path))
	{
		throw std::runtime_error("Access denied.");
	}
	if(!fs::is_directory(path))
	{
		throw std::runtime_error("Not a directory.");
	}
	return std::make_unique<CPathDirectoryIterator>(path);
}

void CDirectoryDevice::MakeDirectory(const char* devicePath)
{
	if(IsGlobalReadOnly())
	{
		throw std::runtime_error("Read-only mode.");
	}
	auto basePath = GetBasePath();
	if(basePath.empty() || HasUnsafeGuestPathSyntax(devicePath))
	{
		throw std::runtime_error("Access denied.");
	}
	auto path = Iop::PathUtils::MakeHostPath(basePath, devicePath);
	if(!Iop::PathUtils::IsInsideBasePath(basePath, path))
	{
		throw std::runtime_error("Access denied.");
	}
	if(!fs::create_directory(path))
	{
		throw std::runtime_error("Failed to create directory.");
	}
}

void CDirectoryDevice::Rename(const char* srcDevicePath, const char* dstDevicePath)
{
	if(IsGlobalReadOnly())
	{
		throw std::runtime_error("Read-only mode.");
	}
	auto basePath = GetBasePath();
	if(basePath.empty() || HasUnsafeGuestPathSyntax(srcDevicePath) || HasUnsafeGuestPathSyntax(dstDevicePath))
	{
		throw std::runtime_error("Access denied.");
	}
	auto srcPath = Iop::PathUtils::MakeHostPath(basePath, srcDevicePath);
	auto dstPath = Iop::PathUtils::MakeHostPath(basePath, dstDevicePath);
	if(!Iop::PathUtils::IsInsideBasePath(basePath, srcPath) || !Iop::PathUtils::IsInsideBasePath(basePath, dstPath))
	{
		throw std::runtime_error("Access denied.");
	}
	fs::rename(srcPath, dstPath);
}
