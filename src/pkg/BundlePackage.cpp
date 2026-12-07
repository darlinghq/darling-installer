// Copyright (C) 2026 Lubos Dolezel
#include "BundlePackage.h"
#include "archive/FileReader.h"
#include "archive/MemoryReader.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <climits>
#include <cstdlib>

static const char* const SCRIPT_NAMES[] = { "preflight", "preinstall", "preupgrade", "postinstall", "postupgrade", "postflight" };

static bool isRegularFile(const std::string& path)
{
	struct stat st;
	return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static bool isDirectory(const std::string& path)
{
	struct stat st;
	return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// A property list file; null if it cannot be read
static CFDictionaryRef copyPlist(const std::string& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return nullptr;
	std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

	CFDataRef data = CFDataCreate(nullptr, (const UInt8*) bytes.data(), bytes.length());
	CFPropertyListRef plist = CFPropertyListCreateWithData(nullptr, data, kCFPropertyListImmutable, nullptr, nullptr);
	CFRelease(data);

	if (plist && CFGetTypeID(plist) != CFDictionaryGetTypeID())
	{
		CFRelease(plist);
		plist = nullptr;
	}
	return (CFDictionaryRef) plist;
}

static std::string stringValue(CFDictionaryRef dict, const char* key)
{
	CFStringRef cfKey = CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8);
	CFTypeRef value = CFDictionaryGetValue(dict, cfKey);
	CFRelease(cfKey);

	if (!value || CFGetTypeID(value) != CFStringGetTypeID())
		return "";

	CFIndex size = CFStringGetMaximumSizeForEncoding(CFStringGetLength((CFStringRef) value), kCFStringEncodingUTF8) + 1;
	std::string str(size, '\0');
	if (!CFStringGetCString((CFStringRef) value, &str[0], size, kCFStringEncodingUTF8))
		return "";
	str.resize(strlen(str.c_str()));
	return str;
}

// An integer, or a string holding one, as some packages write them
static bool numberValue(CFDictionaryRef dict, const char* key, long long& out)
{
	CFStringRef cfKey = CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8);
	CFTypeRef value = CFDictionaryGetValue(dict, cfKey);
	CFRelease(cfKey);

	if (value && CFGetTypeID(value) == CFNumberGetTypeID())
		return CFNumberGetValue((CFNumberRef) value, kCFNumberLongLongType, &out);

	std::string str = stringValue(dict, key);
	char* end;
	if (str.empty())
		return false;
	out = strtoll(str.c_str(), &end, 10);
	return *end == '\0';
}

static bool boolValue(CFDictionaryRef dict, const char* key)
{
	CFStringRef cfKey = CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8);
	CFTypeRef value = CFDictionaryGetValue(dict, cfKey);
	CFRelease(cfKey);

	return value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef) value);
}

static bool hasKey(CFDictionaryRef dict, const char* key)
{
	CFStringRef cfKey = CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8);
	bool has = CFDictionaryContainsKey(dict, cfKey);
	CFRelease(cfKey);
	return has;
}

static std::string xmlEscape(const std::string& str)
{
	std::string out;
	for (char c : str)
	{
		switch (c)
		{
			case '&': out += "&amp;"; break;
			case '<': out += "&lt;"; break;
			case '>': out += "&gt;"; break;
			case '"': out += "&quot;"; break;
			default: out += c;
		}
	}
	return out;
}

// A path below Resources that cannot climb out of it
static bool isSafeRelativePath(const std::string& path)
{
	if (path.empty() || path[0] == '/')
		return false;

	std::stringstream ss(path);
	std::string component;
	while (std::getline(ss, component, '/'))
	{
		if (component == "..")
			return false;
	}
	return true;
}

bool BundlePackage::isBundlePackage(const std::string& path)
{
	return isDirectory(path) && (isRegularFile(path + "/Contents/Info.plist")
		|| isRegularFile(path + "/Contents/Archive.pax.gz") || isRegularFile(path + "/Contents/Archive.pax"));
}

BundlePackage::BundlePackage(const std::string& path)
{
	char resolved[PATH_MAX];

	if (!isBundlePackage(path) || !::realpath(path.c_str(), resolved))
		throw std::runtime_error("Error - the package path specified was invalid: '" + path + "'.");
	m_path = resolved;

	m_name = m_path.substr(m_path.rfind('/') + 1);
	size_t dot = m_name.rfind('.');
	if (dot != std::string::npos && dot > 0)
		m_name.erase(dot);

	CFDictionaryRef info = copyPlist(m_path + "/Contents/Info.plist");
	if (info)
	{
		if (hasKey(info, "IFPkgFlagPackageList") || hasKey(info, "IFPkgFlagComponentDirectory"))
		{
			CFRelease(info);
			throw std::runtime_error("Metapackages in the bundle format are not supported: '" + path + "'.");
		}

		m_identifier = stringValue(info, "CFBundleIdentifier");

		long long major, minor;
		m_version = stringValue(info, "CFBundleShortVersionString");
		if (m_version.empty() && numberValue(info, "IFMajorVersion", major) && numberValue(info, "IFMinorVersion", minor))
			m_version = std::to_string(major) + "." + std::to_string(minor);
		if (m_version.empty())
			m_version = stringValue(info, "CFBundleVersion");

		m_installLocation = stringValue(info, "IFPkgFlagDefaultLocation");
		m_relocatable = boolValue(info, "IFPkgFlagRelocatable");
		numberValue(info, "IFPkgFlagInstalledSize", m_installKBytes);

		std::string action = stringValue(info, "IFPkgFlagAuthorizationAction");
		m_auth = (action.empty() || action == "NoAuthorization") ? "none" : "root";
		CFRelease(info);
	}
	if (isRegularFile(m_path + "/Contents/distribution.dist"))
		throw std::runtime_error("Metapackages in the bundle format are not supported: '" + path + "'.");

	// Packages without an identifier are known by their name, as their receipts are
	if (m_identifier.empty())
		m_identifier = m_name;
	if (m_version.empty())
		m_version = "0";
	if (m_installLocation.empty())
		m_installLocation = "/";
	if (m_auth.empty())
		m_auth = "none";

	// Older packages give the size only in Resources/<name>.sizes ("InstalledSize <KB>")
	if (m_installKBytes == 0)
	{
		std::ifstream sizes(m_path + "/Contents/Resources/" + m_name + ".sizes");
		std::string key;
		long long value;
		while (sizes >> key >> value)
		{
			if (key == "InstalledSize")
				m_installKBytes = value;
		}
	}
}

std::string BundlePackage::firstExisting(const std::vector<std::string>& candidates) const
{
	for (const std::string& c : candidates)
	{
		if (isRegularFile(m_path + "/" + c))
			return m_path + "/" + c;
	}
	return "";
}

// The file of the package that stands for a path of a flat package; empty if there is none
std::string BundlePackage::realPath(const std::string& path) const
{
	if (path == "Payload")
	{
		return firstExisting({ "Contents/Archive.pax.gz", "Contents/Archive.pax",
			"Contents/Resources/" + m_name + ".pax.gz", "Contents/Resources/" + m_name + ".pax" });
	}
	if (path == "Bom")
		return firstExisting({ "Contents/Archive.bom", "Contents/Resources/" + m_name + ".bom" });
	if (path.compare(0, 10, "Resources/") == 0 && isSafeRelativePath(path.substr(10)))
		return firstExisting({ "Contents/" + path });
	return "";
}

std::string BundlePackage::packageInfo() const
{
	std::stringstream xml;

	xml << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
		<< "<pkg-info format-version=\"2\" identifier=\"" << xmlEscape(m_identifier)
		<< "\" version=\"" << xmlEscape(m_version)
		<< "\" install-location=\"" << xmlEscape(m_installLocation)
		<< "\" relocatable=\"" << (m_relocatable ? "true" : "false")
		<< "\" auth=\"" << m_auth << "\">\n"
		<< "<payload installKBytes=\"" << m_installKBytes << "\"/>\n"
		<< "<scripts>\n";

	// The scripts run in place, from Contents/Resources
	for (const char* script : SCRIPT_NAMES)
	{
		std::string file = m_path + "/Contents/Resources/" + script;
		if (isRegularFile(file))
			xml << "<" << script << " file=\"" << xmlEscape(file) << "\"/>\n";
	}
	xml << "</scripts>\n</pkg-info>\n";
	return xml.str();
}

Reader* BundlePackage::openFile(const std::string& path)
{
	if (path == "PackageInfo")
		return new MemoryReader(packageInfo());

	std::string file = realPath(path);
	if (file.empty())
		return nullptr;
	return new FileReader(file);
}

bool BundlePackage::containsFile(const std::string& path)
{
	return path == "PackageInfo" || !realPath(path).empty();
}

bool BundlePackage::fileMode(const std::string& path, unsigned& mode)
{
	struct stat st;
	std::string file = realPath(path);

	if (file.empty() || ::stat(file.c_str(), &st) != 0)
		return false;
	mode = st.st_mode & 07777;
	return true;
}

void BundlePackage::listResources(const std::string& dir, const std::string& prefix, std::vector<std::string>& out) const
{
	DIR* d = opendir(dir.c_str());
	struct dirent* ent;

	if (!d)
		return;
	while ((ent = readdir(d)) != nullptr)
	{
		std::string name = ent->d_name, path = dir + "/" + name;
		struct stat st;

		// Links are left out: in many packages they point to the payload
		if (name == "." || name == ".." || ::lstat(path.c_str(), &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode))
			listResources(path, prefix + name + "/", out);
		else if (S_ISREG(st.st_mode))
			out.push_back(prefix + name);
	}
	closedir(d);
}

std::vector<std::string> BundlePackage::listFiles()
{
	std::vector<std::string> files = { "PackageInfo" };

	if (containsFile("Payload"))
		files.push_back("Payload");
	if (containsFile("Bom"))
		files.push_back("Bom");
	listResources(m_path + "/Contents/Resources", "Resources/", files);
	return files;
}

std::string BundlePackage::scriptsDirectory() const
{
	for (const char* script : SCRIPT_NAMES)
	{
		if (isRegularFile(m_path + "/Contents/Resources/" + script))
			return m_path + "/Contents/Resources";
	}
	return "";
}

std::string BundlePackage::title(const std::vector<std::string>& languages) const
{
	for (const std::string& lang : languages)
	{
		CFDictionaryRef description = copyPlist(m_path + "/Contents/Resources/" + lang + ".lproj/Description.plist");
		if (!description)
			continue;

		std::string title = stringValue(description, "IFPkgDescriptionTitle");
		CFRelease(description);
		if (!title.empty())
			return title;
	}
	return "";
}

bool BundlePackage::documentFile(const std::string& name, const std::vector<std::string>& languages, std::string& path) const
{
	static const char* const extensions[] = { "rtf", "html", "htm", "txt" };
	std::vector<std::string> dirs;

	for (const std::string& lang : languages)
		dirs.push_back("Resources/" + lang + ".lproj/");
	dirs.push_back("Resources/");

	for (const std::string& dir : dirs)
	{
		for (const char* ext : extensions)
		{
			std::string candidate = dir + name + "." + ext;
			if (!realPath(candidate).empty())
			{
				path = candidate;
				return true;
			}
		}
	}
	return false;
}
