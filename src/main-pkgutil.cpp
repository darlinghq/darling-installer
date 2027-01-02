#include <iostream>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include "pkg/FlatPackage.h"
#include "pkg/PackageSignature.h"
#include "pkg/ReceiptsDb.h"
#include "bom/BOMPathElement.h"
#include "bom/BOMFilesBTree.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <functional>
#include <grp.h>
#include <pwd.h>
#include <stdexcept>
#include <regex>
#include <map>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <CoreFoundation/CoreFoundation.h>

namespace
{
	typedef ReceiptsDb::InstalledPackageInfo Receipt;

	enum Option
	{
		kHelp = 1, kForce, kVerbose, kVolume, kOnlyFiles, kOnlyDirs, kRegexp,
		kPkgs, kPkgsPlist, kGroups, kGroupsPlist, kGroupPkgs, kFiles, kLsbom, kPkgGroups, kExportPlist,
		kPkgInfo, kPkgInfoPlist, kFileInfo, kFileInfoPlist, kForget,
		kExpand, kExpandFull, kFlatten, kFlattenFull, kBom, kPayloadFiles, kCheckSignature
	};

	struct Command
	{
		Option option;
		std::string argument, second;
		bool hasArgument;
	};

	// A command whose answer is no: it says so with its exit status only
	struct NothingFound {};

	class PkgUtil
	{
	public:
		std::string volume = "/";
		bool verbose = false, onlyFiles = false, onlyDirs = false, regexp = false;

		void run(const Command& command);

	private:
		typedef std::function<void (const std::string&, const Receipt&)> ReceiptAction;
		typedef std::function<void (const std::string&, const BOMPathElement&)> PathAction;

		std::vector<std::string> matching(const std::string& expression);
		void forReceipts(const std::string& package, const ReceiptAction& action);
		void forPaths(const std::string& package, const PathAction& action);

		void list(const std::string& title, const std::set<std::string>& names);
		void listPackages(const Command& command);
		std::set<std::string> groups();
		void listGroupPackages(const std::string& group);
		void listPackageGroups(const std::string& package, const Receipt& receipt);
		void listFiles(const std::string& package);
		void listBom(const std::string& package);
		void showPackageInfo(const Receipt& receipt);
		void showPackagePlist(const Receipt& receipt, bool paths);
		void showFileInfo(const std::string& path, bool plist);
		void field(const char* name, const std::string& value, size_t width = 12);
		std::string timeOf(const Receipt& receipt);
		[[noreturn]] void noReceipt(const std::string& package);
	};
}

static void printUsage(std::ostream& out)
{
	out << "Usage: pkgutil [OPTIONS] [COMMANDS] ...\n\n"
			"Options:\n"
			"  --help, -h              Show this text\n"
			"  --verbose, -v           Print headings and line up what is printed\n"
			"  --force, -f             Do not ask before doing anything (nothing asks yet)\n"
			"  --volume PATH           Use the receipts of the volume mounted at PATH\n"
			"  --only-files            With --files: only files\n"
			"  --only-dirs             With --files: only directories\n"
			"  --regexp                Package IDs may be regular expressions\n"
			"\n"
			"Receipts of installed packages:\n"
			"  --pkgs, --packages      List the IDs of the installed packages\n"
			"  --pkgs=REGEXP           ... of those that match REGEXP\n"
			"  --pkgs-plist            ... as a property list\n"
			"  --groups                List the package groups\n"
			"  --groups-plist          ... as a property list\n"
			"  --group-pkgs GROUP      List the packages in GROUP\n"
			"  --files PKGID           List the files a package installed\n"
			"  --lsbom PKGID           ... in the format of 'lsbom -s'\n"
			"  --pkg-groups PKGID      List the groups a package is in\n"
			"  --export-plist PKGID    Print everything known about a package as a property list\n"
			"  --pkg-info PKGID        Print version, location and install time of a package\n"
			"  --pkg-info-plist PKGID  ... as a property list\n"
			"  --file-info PATH        Print which packages installed PATH\n"
			"  --file-info-plist PATH  ... as a property list\n"
			"  --forget PKGID          Remove the receipt of a package, but not its files\n"
			"\n"
			"Package files:\n"
			"  --expand PKG DIR        Expand a flat package into the new directory DIR\n"
			"  --expand-full PKG DIR   ... and the payload too\n"
			"  --flatten DIR PKG       Make a flat package of an expanded one\n"
			"  --flatten-full DIR PKG  ... whose payload is expanded too\n"
			"  --bom PKG               Extract the bills of materials into /tmp\n"
			"  --payload-files PKG     List what is in the payload\n"
			"  --check-signature PKG   Verify the signature and print the certificates\n";
}

int main_pkgutil(int argc, char** argv)
{
	static const struct option kOptions[] = {
		{ "help", no_argument, nullptr, kHelp },
		{ "force", no_argument, nullptr, kForce },
		{ "verbose", no_argument, nullptr, kVerbose },
		{ "volume", required_argument, nullptr, kVolume },
		{ "only-files", no_argument, nullptr, kOnlyFiles },
		{ "only-dirs", no_argument, nullptr, kOnlyDirs },
		{ "regexp", no_argument, nullptr, kRegexp },
		{ "pkgs", optional_argument, nullptr, kPkgs },
		{ "packages", optional_argument, nullptr, kPkgs },
		{ "pkgs-plist", no_argument, nullptr, kPkgsPlist },
		{ "groups", no_argument, nullptr, kGroups },
		{ "groups-plist", no_argument, nullptr, kGroupsPlist },
		{ "group-pkgs", required_argument, nullptr, kGroupPkgs },
		{ "files", required_argument, nullptr, kFiles },
		{ "lsbom", required_argument, nullptr, kLsbom },
		{ "pkg-groups", required_argument, nullptr, kPkgGroups },
		{ "export-plist", required_argument, nullptr, kExportPlist },
		{ "pkg-info", required_argument, nullptr, kPkgInfo },
		{ "pkg-info-plist", required_argument, nullptr, kPkgInfoPlist },
		{ "file-info", required_argument, nullptr, kFileInfo },
		{ "file-info-plist", required_argument, nullptr, kFileInfoPlist },
		{ "forget", required_argument, nullptr, kForget },
		{ "expand", required_argument, nullptr, kExpand },
		{ "expand-full", required_argument, nullptr, kExpandFull },
		{ "flatten", required_argument, nullptr, kFlatten },
		{ "flatten-full", required_argument, nullptr, kFlattenFull },
		{ "bom", required_argument, nullptr, kBom },
		{ "payload-files", required_argument, nullptr, kPayloadFiles },
		{ "check-signature", required_argument, nullptr, kCheckSignature },
		{ nullptr, 0, nullptr, 0 }
	};

	PkgUtil tool;
	std::vector<Command> commands;
	int status = 0, c, index = 0;

	// Options apply to all commands, wherever they are; the commands run in the order given
	while ((c = getopt_long(argc, argv, "hfv", kOptions, &index)) != -1)
	{
		switch (c)
		{
			case 'h': case kHelp:
				printUsage(std::cerr);
				return 0;
			case 'f': case kForce:
				break;
			case 'v': case kVerbose:
				tool.verbose = true;
				break;
			case kVolume:
				tool.volume = optarg;
				break;
			case kOnlyFiles:
				tool.onlyFiles = true;
				break;
			case kOnlyDirs:
				tool.onlyDirs = true;
				break;
			case kRegexp:
				tool.regexp = true;
				break;
			case '?': case ':':
				return 1;
			case kExpand: case kExpandFull: case kFlatten: case kFlattenFull:
				if (optind >= argc || argv[optind][0] == '-')
				{
					std::cerr << "error: 'pkgutil --" << kOptions[index].name << "' requires two arguments\n";
					printUsage(std::cerr);
					return 1;
				}
				commands.push_back({ static_cast<Option>(c), optarg, argv[optind++], true });
				break;
			default:
				commands.push_back({ static_cast<Option>(c), optarg ? optarg : "", "", optarg != nullptr });
		}
	}
	if (commands.empty())
	{
		printUsage(std::cerr);
		return 1;
	}

	struct stat st;
	if (::stat(tool.volume.c_str(), &st) != 0)
	{
		std::cerr << "Error using volume '" << tool.volume << "': " << strerror(errno) << ".\n";
		return 2;
	}

	for (size_t i = 0; i < commands.size(); i++)
	{
		if (i > 0)
			std::cout << std::endl;
		try
		{
			tool.run(commands[i]);
		}
		catch (const NothingFound&)
		{
			status = 1;
		}
		catch (const std::exception& e)
		{
			std::cout.flush();
			std::cerr << e.what() << std::endl;
			status = 1;
		}
	}
	std::cout.flush();
	return std::cout.good() ? status : 1;
}

static std::string formatTime(const char* format, double absoluteTime, bool local)
{
	const time_t time = absoluteTime + kCFAbsoluteTimeIntervalSince1970;
	char buffer[64] = "";
	struct tm tm;

	if (local ? localtime_r(&time, &tm) : gmtime_r(&time, &tm))
		strftime(buffer, sizeof(buffer), format, &tm);
	return buffer;
}

// What macOS prints, down to the blanks
static void checkSignature(const std::string& path)
{
	const PackageSignature signature = PackageSignature::check(path);
	const double now = CFAbsoluteTimeGetCurrent();
	std::string name = path;
	char number[16];

	while (name.length() > 1 && name.back() == '/')
		name.pop_back();
	std::cout << "Package \"" << name.substr(name.rfind('/') + 1) << "\":\n   Status: " << signature.status << std::endl;
	if (signature.hasTimestamp)
		std::cout << "   Signed with a trusted timestamp on: " << formatTime("%Y-%m-%d %H:%M:%S +0000", signature.timestamp, false) << std::endl;
	for (size_t i = 0; i < signature.chain.size(); i++)
	{
		const PackageSignature::Certificate& certificate = signature.chain[i];

		if (i == 0)
			std::cout << "   Certificate Chain:\n";
		else
			std::cout << "       ------------------------------------------------------------------------\n";
		snprintf(number, sizeof(number), "%5zu. ", i + 1);
		std::cout << number << certificate.name << std::endl;
		// Only of one that is valid now
		if (certificate.notBefore <= now && now <= certificate.notAfter)
			std::cout << "       Expires: " << formatTime("%Y-%m-%d %H:%M:%S +0000", certificate.notAfter, false) << std::endl;
		std::cout << "       SHA256 Fingerprint:\n           ";
		for (size_t byte = 0; byte < certificate.sha256.length(); byte++)
		{
			snprintf(number, sizeof(number), "%02X", static_cast<unsigned char>(certificate.sha256[byte]));
			std::cout << number;
			if (byte + 1 < certificate.sha256.length())
				std::cout << (byte == 21 ? " \n           " : " ");
		}
		std::cout << std::endl;
	}
	if (!signature.chain.empty())
		std::cout << std::endl;
	if (!signature.trusted)
		throw NothingFound();
}

// Takes over references; everything is a property list object
static CFStringRef newString(const std::string& text)
{
	CFStringRef string = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), text.size(), kCFStringEncodingUTF8, false);
	// File names can be anything
	return string ? string : CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), text.size(), kCFStringEncodingISOLatin1, false);
}

static CFMutableDictionaryRef newDictionary()
{
	return CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static CFMutableArrayRef newArray()
{
	return CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
}

static void put(CFMutableDictionaryRef dictionary, const std::string& key, CFTypeRef value)
{
	CFStringRef string = newString(key);
	CFDictionarySetValue(dictionary, string, value);
	CFRelease(string);
	CFRelease(value);
}

static void put(CFMutableDictionaryRef dictionary, const char* key, const std::string& value)
{
	put(dictionary, std::string(key), newString(value));
}

static void put(CFMutableDictionaryRef dictionary, const char* key, int64_t value)
{
	put(dictionary, std::string(key), CFNumberCreate(nullptr, kCFNumberSInt64Type, &value));
}

static void append(CFMutableArrayRef array, CFTypeRef value)
{
	CFArrayAppendValue(array, value);
	CFRelease(value);
}

static void printPlist(CFPropertyListRef plist)
{
	CFDataRef data = CFPropertyListCreateData(nullptr, plist, kCFPropertyListXMLFormat_v1_0, 0, nullptr);

	CFRelease(plist);
	if (!data)
		throw std::runtime_error("Cannot make a property list");
	std::cout.write(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), CFDataGetLength(data));
	CFRelease(data);
	std::cout.flush();
}

template <typename Strings> static CFMutableArrayRef newStrings(const Strings& strings)
{
	CFMutableArrayRef array = newArray();
	for (const std::string& string : strings)
		append(array, newString(string));
	return array;
}

static void printStrings(const std::set<std::string>& strings)
{
	printPlist(newStrings(strings));
}

void PkgUtil::run(const Command& command)
{
	const std::string& argument = command.argument;

	switch (command.option)
	{
		case kPkgs:
		case kPkgsPlist:
			listPackages(command);
			break;
		case kGroups:
			list("Groups on '" + volume + "':", groups());
			break;
		case kGroupsPlist:
			printStrings(groups());
			break;
		case kGroupPkgs:
			listGroupPackages(argument);
			break;
		case kFiles:
			forReceipts(argument, [this](const std::string& package, const Receipt&) { listFiles(package); });
			break;
		case kLsbom:
			forReceipts(argument, [this](const std::string& package, const Receipt&) { listBom(package); });
			break;
		case kPkgGroups:
			forReceipts(argument, [this](const std::string& package, const Receipt& receipt) { listPackageGroups(package, receipt); });
			break;
		case kExportPlist:
			forReceipts(argument, [this](const std::string&, const Receipt& receipt) { showPackagePlist(receipt, true); });
			break;
		case kPkgInfo:
			forReceipts(argument, [this](const std::string&, const Receipt& receipt) { showPackageInfo(receipt); });
			break;
		case kPkgInfoPlist:
			forReceipts(argument, [this](const std::string&, const Receipt& receipt) { showPackagePlist(receipt, false); });
			break;
		case kFileInfo:
			showFileInfo(argument, false);
			break;
		case kFileInfoPlist:
			showFileInfo(argument, true);
			break;
		case kForget:
			forReceipts(argument, [this](const std::string& package, const Receipt&) {
				ReceiptsDb::removePackage(package.c_str(), volume);
				std::cout << "Forgot package '" << package << "' on '" << volume << "'." << std::endl;
			});
			break;
		case kExpand:
			FlatPackage::expand(argument, command.second, false);
			break;
		case kExpandFull:
			FlatPackage::expand(argument, command.second, true);
			break;
		case kFlatten:
			FlatPackage::flatten(argument, command.second, false);
			break;
		case kFlattenFull:
			FlatPackage::flatten(argument, command.second, true);
			break;
		case kBom:
			for (const std::string& path : FlatPackage::extractBoms(argument))
				std::cout << path << std::endl;
			break;
		case kPayloadFiles:
			FlatPackage::listPayload(argument, [](const std::string& name) { std::cout << name << '\n'; });
			break;
		case kCheckSignature:
			checkSignature(argument);
			break;
		default:
			break;
	}
}

void PkgUtil::noReceipt(const std::string& package)
{
	throw std::runtime_error("No receipt for '" + package + "' found at '" + volume + "'.");
}

// The packages whose whole ID matches
std::vector<std::string> PkgUtil::matching(const std::string& expression)
{
	std::vector<std::string> result;
	try
	{
		const std::regex regex(expression);
		for (const std::string& package : ReceiptsDb::getInstalledPackages(volume))
		{
			if (std::regex_match(package, regex))
				result.push_back(package);
		}
	}
	catch (const std::regex_error&)
	{
		throw std::runtime_error("Not a regular expression: " + expression);
	}
	return result;
}

void PkgUtil::forReceipts(const std::string& package, const ReceiptAction& action)
{
	Receipt receipt;

	if (ReceiptsDb::getInstalledPackageInfo(package.c_str(), receipt, volume))
	{
		action(package, receipt);
		return;
	}

	// pkgutil(1): an expression is only tried when there is no exact match
	const std::vector<std::string> packages = regexp ? matching(package) : std::vector<std::string>();
	if (packages.empty())
		noReceipt(package);
	for (const std::string& match : packages)
	{
		if (!ReceiptsDb::getInstalledPackageInfo(match.c_str(), receipt, volume))
			continue;
		action(match, receipt);
		std::cout << std::endl;
	}
}

static void walk(const std::shared_ptr<BOMFilesBTree>& tree, const std::string& prefix, uint32_t parent,
		const std::function<void (const std::string&, const BOMPathElement&)>& action)
{
	std::map<uint32_t, BOMPathElement> contents;
	std::vector<std::pair<std::string, uint32_t>> order;

	tree->listDirectory(parent, contents);
	for (const auto& item : contents)
		order.push_back({ item.second.name(), item.first });
	std::sort(order.begin(), order.end());
	for (const auto& item : order)
	{
		const BOMPathElement& element = contents[item.second];
		action(prefix + item.first, element);
		if (element.isDirectory() && item.second != parent)
			walk(tree, prefix + item.first + "/", item.second, action);
	}
}

// Everything in the receipt's bill of materials, relative to the install location
void PkgUtil::forPaths(const std::string& package, const PathAction& action)
{
	std::shared_ptr<BOMStore> bom = ReceiptsDb::getInstalledPackageBOM(package.c_str(), volume);
	if (!bom)
		noReceipt(package);
	walk(bom->getFilesTree(), "", BOMFilesBTree::kRootDirectory, action);
}

void PkgUtil::list(const std::string& title, const std::set<std::string>& names)
{
	if (verbose)
		std::cout << title << std::endl;
	for (const std::string& name : names)
		std::cout << (verbose ? "\t" : "") << name << std::endl;
	if (names.empty())
		throw NothingFound();
}

void PkgUtil::listPackages(const Command& command)
{
	std::set<std::string> packages;

	if (command.hasArgument)
	{
		const std::vector<std::string> matches = matching(command.argument);
		packages.insert(matches.begin(), matches.end());
		list("Packages matching '" + command.argument + "' on '" + volume + "':", packages);
		return;
	}
	packages = ReceiptsDb::getInstalledPackages(volume);
	if (command.option == kPkgsPlist)
		printStrings(packages);
	else
		list("Active packages on '" + volume + "':", packages);
}

std::set<std::string> PkgUtil::groups()
{
	std::set<std::string> result;
	Receipt receipt;

	for (const std::string& package : ReceiptsDb::getInstalledPackages(volume))
	{
		if (ReceiptsDb::getInstalledPackageInfo(package.c_str(), receipt, volume))
			result.insert(receipt.groups.begin(), receipt.groups.end());
	}
	return result;
}

void PkgUtil::listGroupPackages(const std::string& group)
{
	std::set<std::string> members;
	Receipt receipt;

	for (const std::string& package : ReceiptsDb::getInstalledPackages(volume))
	{
		if (ReceiptsDb::getInstalledPackageInfo(package.c_str(), receipt, volume)
				&& std::find(receipt.groups.begin(), receipt.groups.end(), group) != receipt.groups.end())
			members.insert(package);
	}
	if (members.empty())
		throw std::runtime_error("No packages found in group '" + group + "' on '" + volume + "'.");
	list("Group '" + group + "' on '" + volume + "' contains the following packages:", members);
}

void PkgUtil::listPackageGroups(const std::string& package, const Receipt& receipt)
{
	if (receipt.groups.empty())
		throw std::runtime_error("Package ID '" + package + "' on '" + volume + "' is not part of any groups.");
	if (verbose)
		std::cout << "Package '" << package << "' on '" << volume << "' is in the following groups:\n";
	for (const std::string& group : receipt.groups)
		std::cout << (verbose ? "\t" : "") << group << std::endl;
}

void PkgUtil::listFiles(const std::string& package)
{
	bool first = true;

	forPaths(package, [&](const std::string& path, const BOMPathElement& element) {
		if (first && verbose)
			std::cout << "Files from '" << package << "' on '" << volume << "':\n";
		first = false;
		// A symbolic link is neither; --only-dirs wins over --only-files
		if (onlyDirs ? element.type() != kBOMFileTypeDirectory : onlyFiles && element.type() != kBOMFileTypeFile)
			return;
		std::cout << (verbose ? "\t" : "") << path << '\n';
	});
	std::cout.flush();
}

void PkgUtil::listBom(const std::string& package)
{
	bool first = true;

	forPaths(package, [&](const std::string& path, const BOMPathElement&) {
		if (first)
			std::cout << ".\n";
		first = false;
		std::cout << "./" << path << '\n';
	});
	std::cout.flush();
}

// "name: value", with verbose the names end in one column
void PkgUtil::field(const char* name, const std::string& value, size_t width)
{
	if (verbose && strlen(name) < width)
		std::cout << std::string(width - strlen(name), ' ');
	std::cout << name << ": " << value << std::endl;
}

std::string PkgUtil::timeOf(const Receipt& receipt)
{
	if (verbose)
		return formatTime("%a %b %e %H:%M:%S %Y", receipt.installDate, true);
	return std::to_string(static_cast<long long>(receipt.installDate + kCFAbsoluteTimeIntervalSince1970));
}

void PkgUtil::showPackageInfo(const Receipt& receipt)
{
	field("package-id", receipt.identifier);
	field("version", receipt.version);
	field("volume", volume);
	field("location", receipt.prefixPath);
	field("install-time", timeOf(receipt));
	if (!receipt.groups.empty())
	{
		std::string names;
		for (const std::string& group : receipt.groups)
			names += group + " ";
		field("groups", names);
	}
}

static void putInstallTime(CFMutableDictionaryRef dictionary, const Receipt& receipt)
{
	put(dictionary, "install-time", static_cast<int64_t>(receipt.installDate + kCFAbsoluteTimeIntervalSince1970));
}

static CFMutableDictionaryRef newPathInfo(const Receipt& receipt, const BOMPathElement& element)
{
	CFMutableDictionaryRef info = newDictionary();
	put(info, "gid", static_cast<int64_t>(element.gid()));
	putInstallTime(info, receipt);
	put(info, "mode", static_cast<int64_t>(element.mode()));
	put(info, "pkg-version", receipt.version);
	put(info, "pkgid", receipt.identifier);
	put(info, "uid", static_cast<int64_t>(element.uid()));
	return info;
}

void PkgUtil::showPackagePlist(const Receipt& receipt, bool paths)
{
	CFMutableDictionaryRef paths_ = nullptr;

	if (paths)
	{
		paths_ = newDictionary();
		try
		{
			forPaths(receipt.identifier, [&](const std::string& path, const BOMPathElement& element) {
				put(paths_, path, newPathInfo(receipt, element));
			});
		}
		catch (...)
		{
			CFRelease(paths_);
			throw;
		}
	}

	CFMutableDictionaryRef info = newDictionary();
	const double version = 1;
	if (!receipt.groups.empty())
		put(info, std::string("groups"), newStrings(receipt.groups));
	put(info, "install-location", receipt.prefixPath);
	putInstallTime(info, receipt);
	if (paths_)
		put(info, std::string("paths"), paths_);
	put(info, "pkg-version", receipt.version);
	put(info, "pkgid", receipt.identifier);
	put(info, std::string("receipt-plist-version"), CFNumberCreate(nullptr, kCFNumberDoubleType, &version));
	put(info, "volume", volume);
	printPlist(info);
	std::cout << std::endl;
}

static std::vector<std::string> components(const std::string& path)
{
	std::vector<std::string> result;

	for (size_t pos = 0; pos < path.length(); )
	{
		const size_t end = std::min(path.find('/', pos), path.length());
		if (end > pos && path.compare(pos, end - pos, ".") != 0)
			result.push_back(path.substr(pos, end - pos));
		pos = end + 1;
	}
	return result;
}

// Follows the path down the bill of materials
static bool findPath(const std::shared_ptr<BOMFilesBTree>& tree, std::vector<std::string>::const_iterator name,
		std::vector<std::string>::const_iterator end, BOMPathElement& element)
{
	uint32_t parent = BOMFilesBTree::kRootDirectory;

	if (name == end)
		return false;
	for (; name != end; ++name)
	{
		std::map<uint32_t, BOMPathElement> contents;
		tree->listDirectory(parent, contents);
		const auto found = std::find_if(contents.begin(), contents.end(),
				[&](const std::pair<const uint32_t, BOMPathElement>& item) { return item.second.name() == *name; });
		if (found == contents.end())
			return false;
		parent = found->first;
		element = found->second;
	}
	return true;
}

static std::string modeText(uint16_t mode)
{
	char octal[16], symbolic[16];
	snprintf(octal, sizeof(octal), "%o", mode);
	strmode(mode, symbolic);
	return std::string(octal) + " (" + symbolic + ")";
}

void PkgUtil::showFileInfo(const std::string& path, bool plist)
{
	const std::vector<std::string> names = components(path);
	CFMutableArrayRef infos = plist ? newArray() : nullptr;

	if (!plist)
	{
		field("volume", volume, 11);
		field("path", path, 11);
	}
	for (const std::string& package : ReceiptsDb::getInstalledPackages(volume))
	{
		Receipt receipt;
		BOMPathElement element;

		if (!ReceiptsDb::getInstalledPackageInfo(package.c_str(), receipt, volume))
			continue;
		const std::vector<std::string> location = components(receipt.prefixPath);
		if (location.size() >= names.size() || !std::equal(location.begin(), location.end(), names.begin()))
			continue;
		const std::shared_ptr<BOMStore> bom = ReceiptsDb::getInstalledPackageBOM(package.c_str(), volume);
		if (!bom || !findPath(bom->getFilesTree(), names.begin() + location.size(), names.end(), element))
			continue;
		if (plist)
		{
			append(infos, newPathInfo(receipt, element));
			continue;
		}

		const struct passwd* user = verbose ? getpwuid(element.uid()) : nullptr;
		const struct group* group = verbose ? getgrgid(element.gid()) : nullptr;
		std::string mode = modeText(element.mode());
		if (!verbose)
			mode.resize(mode.find(' '));
		std::cout << std::endl;
		field("pkgid", receipt.identifier);
		field("pkg-version", receipt.version);
		field("install-time", timeOf(receipt));
		field("uid", std::to_string(element.uid()) + (user ? std::string(" (") + user->pw_name + ")" : ""));
		field("gid", std::to_string(element.gid()) + (group ? std::string(" (") + group->gr_name + ")" : ""));
		field("mode", mode);
	}
	if (plist)
	{
		CFMutableDictionaryRef info = newDictionary();
		put(info, "path", path);
		put(info, std::string("path-info"), infos);
		printPlist(info);
	}
}
