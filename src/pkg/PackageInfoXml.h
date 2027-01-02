#ifndef PACKAGEINFOXML_H
#define PACKAGEINFOXML_H
#include "archive/Reader.h"
#include <memory>
#include <libxml/parser.h>
#include <libxml/xpath.h>
#include <string>
#include <vector>

class PackageInfoXml
{
public:
	PackageInfoXml(std::shared_ptr<Reader> file);
	~PackageInfoXml();
	
	std::string identifier() const;
	std::string version() const;
	
	// Install relative to what path
	std::string installLocation() const;
	
	// Where a package of the system volume group is installed instead of installLocation() when the target is the
	// startup volume (the system-volume-group-install-location attribute); empty when there is none
	std::string systemVolumeGroupInstallLocation() const;

	// Can be installed to a different location than installLocation()?
	bool relocatable() const;
	
	size_t installKBytes() const;
	
	// Whether installing needs administrator rights (the auth attribute)
	bool requiresAuthentication() const;
	
	// The groups the package is a member of (pkgutil --pkg-groups)
	std::vector<std::string> groups() const;
	
	static const char* SCRIPT_PREFLIGHT;
	static const char* SCRIPT_POSTFLIGHT;
	static const char* SCRIPT_PREINSTALL;
	static const char* SCRIPT_PREUPGRADE;
	static const char* SCRIPT_POSTINSTALL;
	static const char* SCRIPT_POSTUPGRADE;
	
	std::string script(const char* phase) const;
private:
	std::string xpathString(const char* xpath) const;
private:
	mutable xmlDocPtr m_doc;
	mutable xmlXPathContextPtr m_context;
};

#endif /* PACKAGEINFOXML_H */

