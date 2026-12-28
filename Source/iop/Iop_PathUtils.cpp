#include <cstring>
#include "Iop_PathUtils.h"

fs::path Iop::PathUtils::MakeHostPath(const fs::path& baseHostPath, const char* guestPath)
{
	if(strlen(guestPath) == 0)
	{
		//If we're not adding anything, just return whatever we had
		//We don't want to introduce a trailing slash since it will
		//break other stuff
		return baseHostPath;
	}
	auto result = baseHostPath;
	result.concat("/");
	result.concat(guestPath);
	return result;
}

bool Iop::PathUtils::IsInsideBasePath(const fs::path& basePath, const fs::path& targetPath)
{
	if(basePath.empty() || targetPath.empty())
	{
		return false;
	}
	std::error_code ec1, ec2;
	auto canonicalBasePath = fs::weakly_canonical(basePath, ec1).lexically_normal();
	auto canonicalTargetPath = fs::weakly_canonical(targetPath, ec2).lexically_normal();
	if(ec1 || ec2 || canonicalBasePath.empty() || canonicalTargetPath.empty())
	{
		return false;
	}

	auto baseStr = canonicalBasePath.native();
	auto targetStr = canonicalTargetPath.native();

	//Strip trailing path separators from base (except filesystem root like "/" or "C:\")
	while(baseStr.size() > 1 && (baseStr.back() == '/' || baseStr.back() == '\\'))
	{
		if(baseStr.size() == 3 && baseStr[1] == ':')
		{
			break;
		}
		baseStr.pop_back();
	}

	if(targetStr.size() < baseStr.size())
	{
		return false;
	}
	if(targetStr.compare(0, baseStr.size(), baseStr) != 0)
	{
		return false;
	}
	if(targetStr.size() == baseStr.size())
	{
		return true;
	}
	const auto nextChar = targetStr[baseStr.size()];
	return (nextChar == '/' || nextChar == '\\') || (baseStr.back() == '/' || baseStr.back() == '\\');
}
