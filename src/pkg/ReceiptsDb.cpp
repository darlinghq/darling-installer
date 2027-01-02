#include "ReceiptsDb.h"
#include <unistd.h>
#include <memory>
#include <CoreFoundation/CFPropertyList.h>
#include <CoreFoundation/CFData.h>
#include <fcntl.h>
#include <stdexcept>
#include <ctime>
#include <sstream>
#include <cstring>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>
#include "archive/FileReader.h"
#include "CFStringUtil.h"

static std::string cfstring2stdstring(CFStringRef str);
static CFStringRef string2cfstring(const char* str);
static void mkdirs(const char* dir);
static std::string getReceiptsPath(const char* identifier, const char* ext, const std::string& volume = "/");

bool ReceiptsDb::getInstalledPackageInfo(const char* identifier, ReceiptsDb::InstalledPackageInfo& info, const std::string& volume)
{
	std::string path;
	CFDataRef data;
	CFDateRef date;
	CFDictionaryRef plist;
	std::unique_ptr<Reader> fileReader;
	std::unique_ptr<UInt8[]> fileData;
	
	path = getReceiptsPath(identifier, ".plist", volume);
	
	if (::access(path.c_str(), F_OK) != 0)
		return false;
	
	fileReader.reset(new FileReader(path));
	fileData.reset(new UInt8[fileReader->length()]);
	
	if (fileReader->read(fileData.get(), fileReader->length(), 0) != fileReader->length())
		throw std::runtime_error("Short read in getInstalledPackageInfo()");
	
	data = CFDataCreate(nullptr, fileData.get(), fileReader->length());
	fileData.reset(nullptr);
	
	plist = (CFDictionaryRef) CFPropertyListCreateWithData(nullptr, data,
			kCFPropertyListImmutable, nullptr, nullptr);
	CFRelease(data);
	
	if (plist == nullptr)
		throw std::runtime_error("Failed to parse plist in getInstalledPackageInfo()");
	
	std::unique_ptr<const void, decltype(&CFRelease)> plistOwner(plist, CFRelease);
	info.identifier = cfstring2stdstring((CFStringRef) CFDictionaryGetValue(plist, CFSTR("PackageIdentifier")));
	info.version = cfstring2stdstring((CFStringRef) CFDictionaryGetValue(plist, CFSTR("PackageVersion")));
	info.prefixPath = cfstring2stdstring((CFStringRef) CFDictionaryGetValue(plist, CFSTR("InstallPrefixPath")));
	info.installProcessName = cfstring2stdstring((CFStringRef) CFDictionaryGetValue(plist, CFSTR("InstallProcessName")));
	info.packageFileName = cfstring2stdstring((CFStringRef) CFDictionaryGetValue(plist, CFSTR("PackageFileName")));
	
	date = (CFDateRef) CFDictionaryGetValue(plist, CFSTR("InstallDate"));
	info.installDate = date != nullptr ? CFDateGetAbsoluteTime(date) : 0;
	
	info.groups.clear();
	CFArrayRef groups = (CFArrayRef) CFDictionaryGetValue(plist, CFSTR("PackageGroups"));
	for (CFIndex i = 0; groups != nullptr && CFGetTypeID(groups) == CFArrayGetTypeID() && i < CFArrayGetCount(groups); i++)
	{
		CFStringRef group = (CFStringRef) CFArrayGetValueAtIndex(groups, i);
		if (CFGetTypeID(group) == CFStringGetTypeID())
			info.groups.push_back(cfstring2stdstring(group));
	}
	
	return true;
}

std::shared_ptr<BOMStore> ReceiptsDb::getInstalledPackageBOM(const char* identifier, const std::string& volume)
{
	std::shared_ptr<BOMStore> store;
	std::string path;
	
	path = getReceiptsPath(identifier, ".bom", volume);
	
	if (::access(path.c_str(), F_OK) != 0)
		return store;
	
	store.reset(new BOMStore(std::make_shared<FileReader>(path)));
	
	return store;
}

// A missing value reads as empty. One that cannot be converted must not: an empty
// prefix would make uninstall remove the BOM names from the root.
static std::string cfstring2stdstring(CFStringRef str)
{
	std::string result;
	
	if (str != nullptr && !cfStringToUtf8(str, result))
		throw std::runtime_error("Receipt holds a string that is not valid Unicode");
	
	return result;
}

static void mkdirs(const char* dir)
{
	std::string str;
	const char* p = dir;
	
	if (::mkdir(dir, 0755) == 0 || errno == EEXIST)
		return;
	
	while (p != nullptr)
	{
		p = strchr(p, '/');
		if (p == nullptr)
			str = dir;
		else
			str.assign(dir, p-dir);
		
		if (::mkdir(str.c_str(), 0755) != 0)
		{
			if (errno != EEXIST)
				break;
		}
		
		if (!p) break;
		p++;
	}
}

void ReceiptsDb::putInstalledPackageInfo(const char* identifier, const ReceiptsDb::InstalledPackageInfo& info)
{
	CFDictionaryRef plist;
	CFTypeRef keys[7], values[7];
	CFIndex count = 6;
	CFDataRef plistData;
	std::string path;
	int fd, wr;
	
	mkdirs(RECEIPTS_DIR);
	
	keys[0] = CFSTR("PackageIdentifier");
	keys[1] = CFSTR("PackageVersion");
	keys[2] = CFSTR("InstallPrefixPath");
	keys[3] = CFSTR("InstallProcessName");
	keys[4] = CFSTR("PackageFileName");
	keys[5] = CFSTR("InstallDate");
	
	values[0] = string2cfstring(info.identifier.c_str());
	values[1] = string2cfstring(info.version.c_str());
	values[2] = string2cfstring(info.prefixPath.c_str());
	values[3] = string2cfstring(info.installProcessName.c_str());
	values[4] = string2cfstring(info.packageFileName.c_str());
	values[5] = CFDateCreate(nullptr, info.installDate);
	
	if (!info.groups.empty())
	{
		CFMutableArrayRef groups = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
		for (const std::string& group : info.groups)
		{
			CFStringRef string = string2cfstring(group.c_str());
			CFArrayAppendValue(groups, string);
			CFRelease(string);
		}
		keys[count] = CFSTR("PackageGroups");
		values[count++] = groups;
	}
	
	plist = CFDictionaryCreate(nullptr, keys, values, count,
			&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	
	for (CFIndex i = 0; i < count; i++)
		CFRelease(values[i]);
	
	plistData = CFPropertyListCreateData(nullptr, plist,
			kCFPropertyListBinaryFormat_v1_0, 0, nullptr);
	CFRelease(plist);
	
	if (plistData == nullptr)
		throw std::runtime_error("Cannot generate .plist");
	
	path = getReceiptsPath(identifier, ".plist");
	fd = ::open(path.c_str(), O_WRONLY|O_CREAT|O_TRUNC, 0644);
	
	if (fd == -1)
	{
		std::stringstream ss;
		ss << "Cannot write plist file: " << strerror(errno) << std::endl;
		throw std::runtime_error(ss.str());
	}
	
	wr = ::write(fd, CFDataGetBytePtr(plistData), CFDataGetLength(plistData));
	CFRelease(plistData);
	
	if (wr == -1)
	{
		std::stringstream ss;
		ss << "Cannot write plist file: " << strerror(errno) << std::endl;
		
		::close(fd);
		throw std::runtime_error(ss.str());
	}
	
	::close(fd);
}

static CFStringRef string2cfstring(const char* str)
{
	return CFStringCreateWithCString(nullptr, str, kCFStringEncodingUTF8);
}

static std::string getReceiptsDirectory(const std::string& volume)
{
	return volume == "/" ? RECEIPTS_DIR : volume + RECEIPTS_DIR;
}

static std::string getReceiptsPath(const char* identifier, const char* ext, const std::string& volume)
{
	std::string path;
	
	if (!ReceiptsDb::isValidIdentifier(identifier))
		throw std::runtime_error(std::string("Invalid package identifier: ") + identifier);
	
	path = getReceiptsDirectory(volume);
	path += '/';
	path += identifier;
	path += ext;
	
	return path;
}

bool ReceiptsDb::isValidIdentifier(const std::string& identifier)
{
	return identifier.find('/') == std::string::npos;
}

std::string ReceiptsDb::getInstalledPackageBOMPath(const char* identifier)
{
	return getReceiptsPath(identifier, ".bom");
}

std::set<std::string> ReceiptsDb::getInstalledPackages(const std::string& volume)
{
	std::set<std::string> rv;
	DIR* d;
	struct dirent* ent;
	
	d = opendir(getReceiptsDirectory(volume).c_str());
	if (!d)
		return rv;
	
	while ((ent = readdir(d)) != nullptr)
	{
		size_t len = strlen(ent->d_name);
		
		if (len > 6 && strcmp(ent->d_name + len - 6, ".plist") == 0)
		{
			ent->d_name[len - 6] = '\0';
			rv.insert(ent->d_name);
		}
	}
	
	closedir(d);
	return rv;
}

void ReceiptsDb::removePackage(const char* identifier, const std::string& volume)
{
	for (const char* ext : { ".bom", ".plist" })
	{
		const std::string path = getReceiptsPath(identifier, ext, volume);
		if (::unlink(path.c_str()) != 0 && errno != ENOENT)
			throw std::runtime_error("Cannot remove the receipt " + path + ": " + strerror(errno));
	}
}
