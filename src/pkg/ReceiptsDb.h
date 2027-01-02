#ifndef RECEIPTSDB_H
#define RECEIPTSDB_H
#include <string>
#include <memory>
#include <set>
#include <vector>
#include "bom/BOMStore.h"

namespace ReceiptsDb
{
	// Corresponds to a plist in RECEIPTS_DIR
	struct InstalledPackageInfo
	{
		std::string identifier, version, prefixPath;
		double installDate; // AbsoluteTime
		std::string packageFileName, installProcessName;
		std::vector<std::string> groups; // the package groups it is a member of
	};
	
	// An identifier names files in the receipts directory. pkgbuild(1) documents no
	// character set, so only what would make it a path is refused.
	bool isValidIdentifier(const std::string& identifier);
	
	// The volume is the directory it is mounted on
	bool getInstalledPackageInfo(const char* identifier, InstalledPackageInfo& info, const std::string& volume = "/");
	std::shared_ptr<BOMStore> getInstalledPackageBOM(const char* identifier, const std::string& volume = "/");
	
	void putInstalledPackageInfo(const char* identifier, const InstalledPackageInfo& info);
	std::string getInstalledPackageBOMPath(const char* identifier);
	
	std::set<std::string> getInstalledPackages(const std::string& volume = "/");
	void removePackage(const char* identifier, const std::string& volume = "/");
}

#endif /* RECEIPTSDB_H */

