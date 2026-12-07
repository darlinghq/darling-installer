// Copyright (C) 2026 Lubos Dolezel
#ifndef BUNDLEPACKAGE_H
#define BUNDLEPACKAGE_H
#include "archive/RandomAccessDirectory.h"
#include <string>
#include <vector>

// A package in the bundle format of Mac OS X 10.1 to 10.4: a directory with Contents/Info.plist,
// a pax (odc cpio) payload, a BOM and the scripts in Contents/Resources. It presents the files
// of a flat package: PackageInfo (made from Info.plist), Payload, Bom and Resources/..., so that
// the Installer handles both formats alike. Metapackages are not supported.
class BundlePackage : public RandomAccessDirectory
{
public:
	BundlePackage(const std::string& path);
	
	// Whether path is a directory in the bundle format
	static bool isBundlePackage(const std::string& path);
	
	Reader* openFile(const std::string& path) override;
	std::vector<std::string> listFiles() override;
	bool containsFile(const std::string& path) override;
	bool fileMode(const std::string& path, unsigned& mode) override;
	
	// Contents/Resources, where the scripts are run from; empty if the package has no scripts
	std::string scriptsDirectory() const;
	// IFPkgDescriptionTitle of the best localization of Description.plist; empty if none
	std::string title(const std::vector<std::string>& languages) const;
	// Resources/<lproj>/<name>.<ext> for the Welcome, ReadMe and License files, as the
	// Resources/... path openFile() takes; false if the package has none
	bool documentFile(const std::string& name, const std::vector<std::string>& languages, std::string& path) const;
private:
	std::string packageInfo() const;
	std::string realPath(const std::string& path) const;
	std::string firstExisting(const std::vector<std::string>& candidates) const;
	void listResources(const std::string& dir, const std::string& prefix, std::vector<std::string>& out) const;
private:
	std::string m_path, m_name; // the bundle, its name without extension
	std::string m_identifier, m_version, m_installLocation, m_auth;
	bool m_relocatable = false;
	long long m_installKBytes = 0;
};

#endif
