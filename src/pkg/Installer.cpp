#include "Installer.h"
#include <stdexcept>
#include <memory>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <iostream>
#include <ostream>
#include <cstring>
#include <sstream>
#include <errno.h>
#include <unistd.h>
#include <cstdlib>
#ifdef __APPLE__ // not in the host test build
#include <copyfile.h>
#endif
#include "archive/XARArchive.h"
#include "archive/FileReader.h"
#include "archive/GzipReader.h"
#include "archive/PbzxReader.h"
#include "archive/CPIOArchive.h"
#include "DistributionXml.h"
#include "PackageInfoXml.h"
#include "ReceiptsDb.h"
#include "Uninstaller.h"
#include <CoreFoundation/CFDate.h>
#include <dirent.h>
#include <fcntl.h>

static std::string stripPackageSuffix(std::string name);

static bool collectScriptResult(pid_t pid, int errorPipe, int& launchError, int& exitCode)
{
	ssize_t received;
	do {
		received = read(errorPipe, &launchError, sizeof(launchError));
	} while (received < 0 && errno == EINTR);
	close(errorPipe);

	int status;
	pid_t waited;
	do {
		waited = waitpid(pid, &status, 0);
	} while (waited < 0 && errno == EINTR);
	if (waited != pid || (received != 0 && received != sizeof(launchError)))
		return false;

	if (WIFEXITED(status))
		exitCode = WEXITSTATUS(status);
	else if (WIFSIGNALED(status))
		exitCode = 128 + WTERMSIG(status);
	else
		return false;
	return true;
}

Installer::Installer(const char* pkg, const char* target)
{
	std::shared_ptr<FileReader> file;
	struct stat st;
	char origCwd[PATH_MAX], resolved[PATH_MAX];
	
	// A flat package is a file, one in the bundle format a directory
	if (::stat(pkg, &st) != 0 || !(S_ISREG(st.st_mode) || (S_ISDIR(st.st_mode) && BundlePackage::isBundlePackage(pkg)))
			|| !::realpath(pkg, resolved))
		throw std::runtime_error(std::string("Error - the package path specified was invalid: '") + pkg + "'.");
	// Scripts get the package's path, and they run in another directory
	m_pkgPath = resolved;
	m_pkg = m_pkgPath.c_str();
	const bool isBundle = S_ISDIR(st.st_mode);
	
	if (target != nullptr)
	{
		const char* path = target;
		
		// DomainKey
		if (strcmp(target, "LocalSystem") == 0)
			path = "/";
		
		if (path[0] != '/' || ::stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
			throw std::runtime_error(std::string("Error trying to locate volume at ") + target);
		m_target = path;
	}
	
	if (isBundle)
	{
		m_bundle = std::make_shared<BundlePackage>(m_pkgPath);
		m_archive = m_bundle;
	}
	else
	{
		file.reset(new FileReader(m_pkgPath));
		m_archive.reset(new XARArchive(file));
	}
	
	getcwd(origCwd, sizeof(origCwd));
	m_originalCwd = origCwd;
}

void Installer::loadChoices()
{
	if (m_choicesLoaded)
		return;
	m_choicesLoaded = true;
	
	std::shared_ptr<Reader> distributionFile(m_archive->openFile("Distribution"));
	if (!distributionFile)
		return;
	
	m_distribution = std::make_shared<DistributionXml>(distributionFile);
	m_choices = m_distribution->choices();
	for (DistributionXml::Choice& c : m_choices)
	{
		auto decided = m_userSelection.find(c.id);
		if (decided != m_userSelection.end())
			c.selected = decided->second;
	}
	evaluateChoiceExpressions();
}

// The script context of the Distribution; null if JavaScriptCore is not available
ChoiceScript* Installer::script()
{
	if (!m_scriptTried)
	{
		m_scriptTried = true;
		m_script = ChoiceScript::create(m_target.empty() ? "/" : m_target);
		if (m_script)
		{
			m_script->setRunner([this](const std::string& program, const std::vector<std::string>& args, int& exitCode) {
				return runResource(program, args, exitCode);
			});
		}
		
		if (m_script && m_distribution)
		{
			for (const std::string& source : m_distribution->scripts())
			{
				std::string error;
				if (!m_script->addScript(source, error))
					warn("a <script> of the package failed: " + error);
			}
		}
	}
	return m_script.get();
}

// -1, 0 or 1 as system.compareVersions; dot separated numbers
static int compareVersionStrings(const std::string& a, const std::string& b)
{
	size_t i = 0, j = 0;
	
	while (i < a.length() || j < b.length())
	{
		long x = 0, y = 0;
		
		if (i < a.length())
		{
			x = strtol(a.c_str() + i, nullptr, 10);
			size_t dot = a.find('.', i);
			i = (dot == std::string::npos) ? a.length() : dot + 1;
		}
		if (j < b.length())
		{
			y = strtol(b.c_str() + j, nullptr, 10);
			size_t dot = b.find('.', j);
			j = (dot == std::string::npos) ? b.length() : dot + 1;
		}
		if (x != y)
			return x < y ? -1 : 1;
	}
	return 0;
}

// What the JavaScript sees of the choices: their state and how their packages relate to the installed ones
std::vector<ChoiceScript::ChoiceState> Installer::choiceStates()
{
	std::vector<ChoiceScript::ChoiceState> states;
	
	for (const DistributionXml::Choice& c : m_choices)
	{
		ChoiceScript::ChoiceState state;
		int notInstalled = 0, same = 0, upgrades = 0, downgrades = 0;
		
		state.id = c.id;
		state.title = c.title;
		state.description = c.description;
		state.selected = c.selected;
		state.enabled = c.enabled;
		state.visible = c.visible;
		
		for (const std::string& pkgId : c.pkgref)
		{
			DistributionXml::PkgRef ref;
			ReceiptsDb::InstalledPackageInfo installed;
			
			if (!m_distribution->package(pkgId, ref))
				continue;
			state.packages.push_back({ pkgId, ref.version });
			
			// An id that cannot name a receipt is simply not installed
			if (!ReceiptsDb::isValidIdentifier(pkgId) || !ReceiptsDb::getInstalledPackageInfo(pkgId.c_str(), installed))
				notInstalled++;
			else
			{
				int cmp = compareVersionStrings(ref.version, installed.version);
				if (cmp > 0) upgrades++;
				else if (cmp < 0) downgrades++;
				else same++;
			}
		}
		
		// clean: none installed; installed: all installed; upgrade/downgrade: all newer/older; otherwise mixed
		int total = notInstalled + same + upgrades + downgrades;
		if (total == 0 || notInstalled == total) state.packageUpgradeAction = "clean";
		else if (same == total) state.packageUpgradeAction = "installed";
		else if (upgrades == total) state.packageUpgradeAction = "upgrade";
		else if (downgrades == total) state.packageUpgradeAction = "downgrade";
		else state.packageUpgradeAction = "mixed";
		
		states.push_back(state);
	}
	return states;
}

// Evaluates the JavaScript expressions of selected/enabled/visible. A choice can
// refer to other choices, so evaluate until the states settle.
void Installer::evaluateChoiceExpressions()
{
	bool any = false;
	for (const DistributionXml::Choice& c : m_choices)
		any = any || !c.expressions.empty();
	
	ChoiceScript* js = any ? script() : nullptr;
	if (js == nullptr)
		return;
	
	for (int pass = 0; pass < 5; pass++)
	{
		bool changed = false;
		
		js->setChoices(choiceStates());
		
		for (DistributionXml::Choice& c : m_choices)
		{
			for (const auto& e : c.expressions)
			{
				// what the user decided is not up to the condition any more
				if (e.first == "selected" && m_userSelection.count(c.id))
					continue;
				bool value, *field = e.first == "selected" ? &c.selected : (e.first == "enabled" ? &c.enabled : &c.visible);
				std::string error;
				
				if (!js->evaluate(e.second, value, error))
				{
					c.evalErrors[e.first] = error;
					continue;
				}
				c.evalErrors.erase(e.first);
				if (*field != value)
				{
					*field = value;
					changed = true;
				}
			}
		}
		if (!changed)
			break;
	}
	
	// what could not be evaluated keeps its default
	for (DistributionXml::Choice& c : m_choices)
	{
		c.unevaluated.clear();
		for (const auto& e : c.evalErrors)
			c.unevaluated.push_back(e.first);
	}
}

bool Installer::isPackageActive(const std::string& pkgId, const DistributionXml::PkgRef& ref)
{
	if (ref.activeExpression.empty())
		return ref.active;
	
	ChoiceScript* js = script();
	std::string error;
	bool value;
	
	if (js != nullptr)
	{
		js->setChoices(choiceStates());
		
		if (js->evaluate(ref.activeExpression, value, error))
			return value && ref.active;
	}
	warn("package " + pkgId + ": the JavaScript in 'active' is not evaluated"
			+ (error.empty() ? " (JavaScriptCore is not available)" : " (" + error + ")") + "; treating the package as active");
	return ref.active;
}

// The user is asked before a package runs one of its programs; only a terminal can be asked
bool Installer::confirmExternalProgram(const std::string& program, const std::vector<std::string>& args)
{
	std::string command = program;
	for (const std::string& a : args)
		command += " " + a;
	
	return m_delegate->confirmExternalProgram(command);
}

// The Resources directory of the package, extracted to a temporary directory
bool Installer::extractResources()
{
	if (!m_resourcesDir.empty())
		return true;
	
	char dir[] = "/tmp/installerResourcesXXXXXX";
	if (!mkdtemp(dir))
		return false;
	m_resourcesDir = dir;
	
	for (const std::string& path : m_archive->listFiles())
	{
		if (path.compare(0, 10, "Resources/") != 0)
			continue;
		
		std::string dest = m_resourcesDir + "/" + path.substr(10);
		unsigned mode;
		
		if (!isSafeArchivePath(path))
			continue;
		mkParentDirs(dest.c_str(), 0755);
		
		std::shared_ptr<Reader> file(m_archive->openFile(path));
		if (!file)
			continue;
		extractFile(file, dest.c_str(), nullptr);
		::chmod(dest.c_str(), m_archive->fileMode(path, mode) ? (mode & 0777) : 0644);
	}
	return true;
}

// system.run/runOnce: launch a program of the package's Resources directory. Returns
// false if it was not executed: during an information query, without allow-external-scripts,
// or when the user does not agree.
bool Installer::runResource(const std::string& program, const std::vector<std::string>& args, int& exitCode)
{
	if (!m_installing)
		return false;
	
	if (program.empty() || program[0] == '/' || !isSafeArchivePath(program))
	{
		warn("refusing to run '" + program + "': not a program of the package's Resources");
		return false;
	}
	if (!m_distribution || !m_distribution->allowExternalScripts())
	{
		warn("the package runs '" + program + "', but allow-external-scripts is not enabled");
		return false;
	}
	if (m_allowedPrograms.count(program) == 0)
	{
		if (!confirmExternalProgram(program, args))
			return false;
		m_allowedPrograms.insert(program);
	}
	if (!extractResources())
		return false;
	
	std::vector<std::string> argvStrings = { m_resourcesDir + "/" + program };
	argvStrings.insert(argvStrings.end(), args.begin(), args.end());
	std::vector<char*> argv;
	for (std::string& a : argvStrings)
		argv.push_back(&a[0]);
	argv.push_back(nullptr);
	
	int pipes[2];
	if (pipe(pipes) != 0)
		return false;
	std::cout << std::flush;
	
	pid_t pid = fork();
	if (pid == 0)
	{
		close(pipes[0]);
		fcntl(pipes[1], F_SETFD, FD_CLOEXEC);
		
		chdir(m_resourcesDir.c_str());
		setenv("COMMAND_LINE_INSTALL", "1", 1);
		setenv("PACKAGE_PATH", m_pkg, 1);
		setenv("DSTVOLUME", m_target.c_str(), 1);
		setenv("INSTALLER_TEMP", m_resourcesDir.c_str(), 1);
		
		execv(argv[0], argv.data());
		int err = errno;
		write(pipes[1], &err, sizeof(err));
		_exit(127);
	}
	
	close(pipes[1]);
	if (pid < 0)
	{
		close(pipes[0]);
		return false;
	}

	int launchError = 0;
	if (!collectScriptResult(pid, pipes[0], launchError, exitCode))
	{
		warn("cannot collect result for '" + program + "'");
		return false;
	}
	if (launchError != 0)
	{
		warn("cannot run '" + program + "': " + strerror(launchError));
		return false;
	}
	return true;
}

// <installation-check> and <volume-check>: a script returning false stops the
// installation, unless it sets my.result.type to Warn.
// The first failing check decides: a fatal result ends the evaluation, a warning is kept
Installer::CheckResult Installer::evaluateChecks()
{
	CheckResult result = { CheckResult::Pass, "" };
	
	if (!m_distribution)
		return result;
	
	const std::pair<const char*, std::string> checks[] = {
		{ "installation-check", m_distribution->installationCheck() },
		{ "volume-check", m_distribution->volumeCheck() },
	};
	for (const auto& check : checks)
	{
		if (check.second.empty())
			continue;
		
		ChoiceScript* js = script();
		std::string error;
		bool passed;
		
		if (js == nullptr || !js->evaluate(check.second, passed, error))
		{
			warn(std::string("the ") + check.first + " script is not evaluated"
					+ (error.empty() ? " (JavaScriptCore is not available)" : " (" + error + ")") + "; continuing");
			continue;
		}
		if (passed)
			continue;
		
		std::string message = js->resultMessage();
		if (js->resultType() == "Warn")
		{
			if (result.type == CheckResult::Pass)
				result = { CheckResult::Warn, message };
		}
		else
		{
			return { CheckResult::Fatal, message.empty() ? std::string("The ") + check.first + " of the package failed" : message };
		}
	}
	return result;
}

void Installer::runChecks()
{
	CheckResult result = evaluateChecks();
	
	if (result.type == CheckResult::Fatal)
		throw std::runtime_error(result.message);
	if (result.type == CheckResult::Warn)
		warn(result.message);
}

Installer::CheckResult Installer::checkInstallation()
{
	loadChoices();
	return evaluateChecks();
}

void Installer::applyChoiceChanges(const std::vector<ChoiceChange>& changes)
{
	loadChoices();
	
	for (const ChoiceChange& change : changes)
	{
		// A change naming a choice the package lacks is ignored
		for (DistributionXml::Choice& c : m_choices)
		{
			if (c.id != change.identifier)
				continue;
			
			if (change.toggle)
				m_userSelection[c.id] = c.selected = !c.selected;
			else if (change.attribute == "selected")
				m_userSelection[c.id] = c.selected = change.value != 0;
			else if (change.attribute == "enabled")
				c.enabled = change.value != 0;
			else if (change.attribute == "visible")
				c.visible = change.value != 0;
			else if (change.attribute == "customLocation")
				warn("customLocation for choice " + c.id + " is not supported");
		}
	}
	// a change can implicitly change other choices
	evaluateChoiceExpressions();
}

// ---- For a user interface ----------------------------------------------------

std::string Installer::title()
{
	loadChoices();
	if (m_distribution && !m_distribution->title().empty())
		return m_distribution->title();
	if (m_bundle && !m_bundle->title(m_languages).empty())
		return m_bundle->title(m_languages);
	return stripPackageSuffix(m_pkg);
}

static std::string mimeTypeOfFile(const std::string& file)
{
	size_t dot = file.rfind('.');
	std::string ext = dot == std::string::npos ? "" : file.substr(dot + 1);
	
	for (char& c : ext)
		c = tolower(c);
	if (ext == "html" || ext == "htm") return "text/html";
	if (ext == "rtf") return "text/rtf";
	if (ext == "rtfd") return "text/rtfd";
	return "text/plain";
}

bool Installer::resource(const char* element, Resource& resource)
{
	loadChoices();
	if (!m_distribution && m_bundle)
		return bundleResource(element, resource);
	if (!m_distribution)
		return false;
	
	std::string file;
	if (!m_distribution->resourceFile(element, file, resource.mimeType))
		return false;
	if (resource.mimeType.empty())
		resource.mimeType = mimeTypeOfFile(file);
	if (!isSafeArchivePath(file) || file[0] == '/')
		return false;
	
	// the localizations first, then the Resources directory itself
	std::vector<std::string> candidates;
	for (const std::string& lang : m_languages)
		candidates.push_back("Resources/" + lang + ".lproj/" + file);
	candidates.push_back("Resources/" + file);
	
	for (const std::string& path : candidates)
	{
		std::shared_ptr<Reader> reader(m_archive->openFile(path));
		if (!reader)
			continue;
		
		resource.data.resize(reader->length());
		if (!resource.data.empty() && reader->read(&resource.data[0], resource.data.size(), 0) != (int32_t) resource.data.size())
			return false;
		return true;
	}
	return false;
}

// A package in the bundle format has its Welcome, ReadMe and License files in Resources
bool Installer::bundleResource(const char* element, Resource& resource)
{
	static const std::map<std::string, std::string> names = {
		{ "welcome", "Welcome" }, { "readme", "ReadMe" }, { "license", "License" }
	};
	auto name = names.find(element);
	std::string path;
	
	if (name == names.end() || !m_bundle->documentFile(name->second, m_languages, path))
		return false;
	
	std::shared_ptr<Reader> reader(m_archive->openFile(path));
	if (!reader)
		return false;
	resource.mimeType = mimeTypeOfFile(path);
	resource.data.resize(reader->length());
	return resource.data.empty() || reader->read(&resource.data[0], resource.data.size(), 0) == (int32_t) resource.data.size();
}

bool Installer::setTarget(const std::string& target)
{
	struct stat st;
	std::string path = (target == "LocalSystem") ? "/" : target;
	
	if (path.empty() || path[0] != '/' || ::stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		return false;
	if (path == m_target)
		return true;
	
	m_target = path;
	// the scripts see the mount point of the target: evaluate everything again
	m_script.reset();
	m_scriptTried = false;
	if (m_choicesLoaded)
	{
		m_choicesLoaded = false;
		m_choices.clear();
		loadChoices();
	}
	return true;
}

Installer::ChoiceNode Installer::nodeForLine(const DistributionXml::Line& line)
{
	ChoiceNode node;
	const DistributionXml::Choice* c = findChoice(line.choice);
	
	node.id = line.choice;
	node.selected = node.enabled = node.visible = false;
	node.installKBytes = 0;
	node.selectionState = 0;
	if (c == nullptr)
		return node;
	
	node.title = c->title.empty() ? c->id : c->title;
	node.description = c->description;
	node.selected = c->selected;
	node.enabled = c->enabled;
	node.visible = c->visible;
	node.selectionState = selectionState(line);
	
	for (const std::string& pkgId : c->pkgref)
	{
		DistributionXml::PkgRef ref;
		
		if (m_distribution->package(pkgId, ref) && isPackageActive(pkgId, ref))
			node.installKBytes += ref.installKbytes;
	}
	for (const DistributionXml::Line& child : line.children)
		node.children.push_back(nodeForLine(child));
	return node;
}

std::vector<Installer::ChoiceNode> Installer::choiceTree()
{
	std::vector<ChoiceNode> rv;
	
	loadChoices();
	if (!m_distribution)
		return rv;
	for (const DistributionXml::Line& line : m_distribution->outline())
		rv.push_back(nodeForLine(line));
	return rv;
}

void Installer::setSelectedWithChildren(const DistributionXml::Line& line, bool selected)
{
	for (DistributionXml::Choice& c : m_choices)
	{
		if (c.id == line.choice)
			m_userSelection[c.id] = c.selected = selected;
	}
	for (const DistributionXml::Line& child : line.children)
		setSelectedWithChildren(child, selected);
}

static const DistributionXml::Line* findLine(const std::vector<DistributionXml::Line>& lines, const std::string& id)
{
	for (const DistributionXml::Line& l : lines)
	{
		if (l.choice == id)
			return &l;
		if (const DistributionXml::Line* found = findLine(l.children, id))
			return found;
	}
	return nullptr;
}

// Selecting a choice that has subchoices selects all of them
void Installer::setChoiceSelected(const std::string& id, bool selected)
{
	loadChoices();
	if (!m_distribution)
		return;
	
	std::vector<DistributionXml::Line> outline = m_distribution->outline();
	if (const DistributionXml::Line* line = findLine(outline, id))
		setSelectedWithChildren(*line, selected);
	else
	{
		for (DistributionXml::Choice& c : m_choices)
		{
			if (c.id == id)
				m_userSelection[id] = c.selected = selected;
		}
	}
	evaluateChoiceExpressions();
}

size_t Installer::requiredKilobytes()
{
	size_t total = 0;
	
	loadChoices();
	if (!m_distribution)
	{
		m_subdir = "";
		return loadPackageInfo()->installKBytes();
	}
	for (const DistributionXml::Choice& c : m_choices)
	{
		if (!c.selected)
			continue;
		for (const std::string& pkgId : c.pkgref)
		{
			DistributionXml::PkgRef ref;
			if (m_distribution->package(pkgId, ref) && isPackageActive(pkgId, ref))
				total += ref.installKbytes;
		}
	}
	return total;
}


static void indent(std::ostream& out, int depth)
{
	for (int i = 0; i < depth; i++)
		out << "    ";
}

static std::string xmlText(const std::string& s)
{
	std::string rv;
	for (char c : s)
	{
		switch (c)
		{
			case '&': rv += "&amp;"; break;
			case '<': rv += "&lt;"; break;
			case '>': rv += "&gt;"; break;
			default: rv += c;
		}
	}
	return rv;
}

static void plistHeader(std::ostream& out)
{
	out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
		"<plist version=\"1.0\">\n";
}

static std::string fileURL(const std::string& path, const std::string& fragment)
{
	std::string url = "file://localhost";
	static const char* hex = "0123456789ABCDEF";
	
	for (unsigned char c : path)
	{
		if (isalnum(c) || strchr("/-._~", c))
			url += c;
		else
		{
			url += '%';
			url += hex[c >> 4];
			url += hex[c & 15];
		}
	}
	return url + "#" + fragment;
}

const DistributionXml::Choice* Installer::findChoice(const std::string& id) const
{
	for (const DistributionXml::Choice& c : m_choices)
	{
		if (c.id == id)
			return &c;
	}
	return nullptr;
}

// 1: the choice (or all of its subchoices) is selected, 0: none, -1: some of them
int Installer::selectionState(const DistributionXml::Line& line) const
{
	const DistributionXml::Choice* c = findChoice(line.choice);
	
	if (line.children.empty())
		return (c != nullptr && c->selected) ? 1 : 0;
	return selectionState(line.children);
}

int Installer::selectionState(const std::vector<DistributionXml::Line>& lines) const
{
	bool any = false, all = true;
	
	for (const DistributionXml::Line& l : lines)
	{
		int state = selectionState(l);
		any = any || state != 0;
		all = all && state == 1;
	}
	return all ? 1 : (any ? -1 : 0);
}

void Installer::printChoice(std::ostream& out, int depth, const std::string& id, const std::string& title,
		bool enabled, bool visible, int selected, size_t kbytes, const std::vector<std::string>& packages,
		const std::vector<DistributionXml::Line>& children)
{
	indent(out, depth); out << "<dict>\n";
	indent(out, depth + 1); out << "<key>childItems</key>\n";
	if (children.empty())
	{
		indent(out, depth + 1); out << "<array/>\n";
	}
	else
	{
		indent(out, depth + 1); out << "<array>\n";
		for (const DistributionXml::Line& l : children)
			printLine(out, depth + 2, l);
		indent(out, depth + 1); out << "</array>\n";
	}
	indent(out, depth + 1); out << "<key>choiceIdentifier</key>\n";
	indent(out, depth + 1); out << "<string>" << xmlText(id) << "</string>\n";
	indent(out, depth + 1); out << "<key>choiceIsEnabled</key>\n";
	indent(out, depth + 1); out << (enabled ? "<true/>" : "<false/>") << "\n";
	indent(out, depth + 1); out << "<key>choiceIsSelected</key>\n";
	indent(out, depth + 1); out << "<integer>" << selected << "</integer>\n";
	indent(out, depth + 1); out << "<key>choiceIsVisible</key>\n";
	indent(out, depth + 1); out << (visible ? "<true/>" : "<false/>") << "\n";
	indent(out, depth + 1); out << "<key>choiceSizeInKilobytes</key>\n";
	indent(out, depth + 1); out << "<integer>" << kbytes << "</integer>\n";
	indent(out, depth + 1); out << "<key>choiceTitle</key>\n";
	indent(out, depth + 1); out << "<string>" << xmlText(title) << "</string>\n";
	indent(out, depth + 1); out << "<key>pathsOfActivePackagesInChoice</key>\n";
	if (packages.empty())
	{
		indent(out, depth + 1); out << "<array/>\n";
	}
	else
	{
		indent(out, depth + 1); out << "<array>\n";
		for (const std::string& p : packages)
		{
			indent(out, depth + 2); out << "<string>" << xmlText(p) << "</string>\n";
		}
		indent(out, depth + 1); out << "</array>\n";
	}
	indent(out, depth); out << "</dict>\n";
}

void Installer::printLine(std::ostream& out, int depth, const DistributionXml::Line& line)
{
	const DistributionXml::Choice* c = findChoice(line.choice);
	std::vector<std::string> packages;
	size_t kbytes = 0;
	
	if (c == nullptr)
		return;
	
	char* real = realpath(m_pkg, nullptr);
	std::string pkgPath = real ? real : m_pkg;
	free(real);
	
	for (const std::string& pkgId : c->pkgref)
	{
		DistributionXml::PkgRef ref;
		
		if (!m_distribution->package(pkgId, ref) || !isPackageActive(pkgId, ref))
			continue;
		
		std::string sub = ref.path;
		if (!sub.empty() && sub[0] == '#')
			sub.erase(0, 1);
		packages.push_back(fileURL(pkgPath, sub));
		kbytes += ref.installKbytes;
	}
	
	printChoice(out, depth, c->id, c->title.empty() ? c->id : c->title, c->enabled, c->visible,
			selectionState(line), kbytes, packages, line.children);
}

// QUIRK: the hierarchy is wrapped in a root choice named __ROOT_CHOICE_IDENT_<title> whose selection
// is -1 when its subchoices differ (1 all, 0 none); a choice's size is the sum of its active
// packages; package paths are file://localhost URLs with the subpackage as the fragment.
// Not documented. Evidence: black-box observation on macOS 26.7.3 (tier 2).
// Tests: "-showChoicesXML: root choice with mixed selection", "-showChoicesXML: a leaf choice"
void Installer::printChoicesXML(std::ostream& out)
{
	loadChoices();
	plistHeader(out);
	
	if (!m_distribution)
	{
		out << "<array/>\n</plist>\n";
		return;
	}
	
	std::vector<DistributionXml::Line> outline = m_distribution->outline();
	
	out << "<array>\n";
	printChoice(out, 1, "__ROOT_CHOICE_IDENT_" + m_distribution->title(), m_distribution->title(), true, true,
			selectionState(outline), 0, {}, outline);
	out << "</array>\n</plist>\n";
}

static void collectLines(const std::vector<DistributionXml::Line>& lines, std::vector<std::string>& ids)
{
	for (const DistributionXml::Line& l : lines)
	{
		ids.push_back(l.choice);
		collectLines(l.children, ids);
	}
}

// QUIRK: -showChoiceChangesXML and -showChoicesAfterApplyingChangesXML list visible, enabled and
// selected (in that order, selected as 0/1, the others as booleans) for each choice, and a
// change naming an unknown choice is ignored without an error. -showChoiceChangesXML is not in
// the tool's -help. Evidence: black-box observation on macOS 26.7.3 (tier 2).
// Tests: "-showChoiceChangesXML: visible, enabled and selected per choice", "-showChoicesAfterApplyingChangesXML with a dict file"
void Installer::printChoiceChanges(std::ostream& out)
{
	loadChoices();
	plistHeader(out);
	
	std::vector<std::string> ids;
	if (m_distribution)
		collectLines(m_distribution->outline(), ids);
	
	if (ids.empty())
	{
		out << "<array/>\n</plist>\n";
		return;
	}
	
	out << "<array>\n";
	for (const std::string& id : ids)
	{
		const DistributionXml::Choice* c = findChoice(id);
		if (c == nullptr)
			continue;
		
		struct { const char* attribute; bool isBool; int value; } attrs[] = {
			{ "visible", true, c->visible }, { "enabled", true, c->enabled }, { "selected", false, c->selected },
		};
		for (const auto& a : attrs)
		{
			out << "    <dict>\n"
				"        <key>attributeSetting</key>\n"
				"        " << (a.isBool ? (a.value ? "<true/>" : "<false/>") : (a.value ? "<integer>1</integer>" : "<integer>0</integer>")) << "\n"
				"        <key>choiceAttribute</key>\n"
				"        <string>" << a.attribute << "</string>\n"
				"        <key>choiceIdentifier</key>\n"
				"        <string>" << xmlText(id) << "</string>\n"
				"    </dict>\n";
		}
	}
	out << "</array>\n</plist>\n";
}

void Installer::info(const std::string& text)
{
	m_delegate->message(InstallerDelegate::Info, text);
}

void Installer::warn(const std::string& text)
{
	m_delegate->message(InstallerDelegate::Warning, text);
}

void Installer::phase(const std::string& name, double percent)
{
	m_delegate->phase(name, percent);
}

Installer::~Installer()
{
	if (!m_resourcesDir.empty())
		removeDirectory(m_resourcesDir.c_str());
}

static std::string stripPackageSuffix(std::string name)
{
	size_t slash = name.rfind('/');
	if (slash != std::string::npos)
		name.erase(0, slash + 1);
	if (name.length() > 4 && name.compare(name.length() - 4, 4, ".pkg") == 0)
		name.erase(name.length() - 4);
	return name;
}

std::vector<std::string> Installer::domains()
{
	std::shared_ptr<Reader> distributionFile(m_archive->openFile("Distribution"));
	
	// Only a distribution can enable domains
	if (!distributionFile)
		return {};
	return DistributionXml(distributionFile).domains();
}

std::vector<Installer::PackageSummary> Installer::packageSummaries()
{
	std::vector<PackageSummary> rv;
	std::string subdir;
	
	loadChoices();
	if (!m_distribution)
	{
		m_subdir = "";
		std::shared_ptr<PackageInfoXml> info = loadPackageInfo();
		rv.push_back({ stripPackageSuffix(m_pkg), info->installKBytes(), info->requiresAuthentication() });
		return rv;
	}
	
	for (const DistributionXml::Choice& c : m_choices)
	{
		if (!c.selected)
			continue;
		
		for (const std::string& pkgId : c.pkgref)
		{
			DistributionXml::PkgRef ref;
			
			if (!m_distribution->package(pkgId, ref))
				throw std::runtime_error("Cannot find <pkg-ref> with id '" + pkgId + "'");
			if (!isPackageActive(pkgId, ref))
				continue;
			
			subdir = ref.path;
			if (!subdir.empty() && subdir[0] == '#')
				subdir.erase(0, 1);
			
			m_subdir = subdir.c_str();
			std::shared_ptr<PackageInfoXml> info = loadPackageInfo();
			rv.push_back({ stripPackageSuffix(subdir), info->installKBytes(), info->requiresAuthentication() });
		}
	}
	m_subdir = "";
	return rv;
}

void Installer::installPackage()
{
	if (m_target.empty())
		throw std::runtime_error("Must specify -target");
	m_installing = true;
	
	// If "Distribution" file exists, then read it and find out choices enabled by default (normally located in subdirectories)
	// If no "Distribution" file exists, then there are no subdirectories and we proceed with installation
	loadChoices();
	if (m_distribution)
	{
		const std::shared_ptr<DistributionXml>& distribution = m_distribution;
		
		runChecks();
		
		info("Package name is " + distribution->title());
		info("Installing at base path " + m_target);
		
		for (const DistributionXml::Choice& c : m_choices)
		{
			if (!c.selected)
				continue;
			
			std::string choiceTitle = c.title;
			// Fallback to using id as a replacement for title
			if (choiceTitle.empty())
				choiceTitle = c.id;
			
			for (const std::string& attr : c.unevaluated)
			{
				if (attr.find("selected") == std::string::npos)
					continue; // enabled/visible only matter to a user interface
				auto err = c.evalErrors.find(attr);
				warn("choice " + choiceTitle + ": the JavaScript in '" + attr + "' is not evaluated"
						+ (err == c.evalErrors.end() ? " (JavaScriptCore is not available)" : " (" + err->second + ")")
						+ "; treating the choice as selected");
			}
			
			info("Installing selected choice " + choiceTitle);
			
			for (const std::string& pkgId : c.pkgref)
			{
				DistributionXml::PkgRef pkgref;
				
				if (!distribution->package(pkgId, pkgref))
				{
					std::stringstream ss;
					ss << "Cannot find <pkg-ref> with id '" << pkgId << "'";
					throw std::runtime_error(ss.str());
				}
				
				if (!isPackageActive(pkgId, pkgref))
					continue;
				
				const char* path = pkgref.path.c_str();
				if (*path == '#')
					path++;
				installPayload(path);
			}
		}
	}
	else
	{
		installPayload();
	}
	
	chdir(m_originalCwd.c_str());
	
	info("Installation complete");
}

std::string Installer::getSubdirFilePath(const char* fileName)
{
	std::string path;
	
	path = m_subdir;
	if (!path.empty())
		path += '/';
	path += fileName;
	
	return path;
}

std::shared_ptr<PackageInfoXml> Installer::loadPackageInfo()
{
	std::string path;
	std::shared_ptr<Reader> pkgInfoFile;
	
	path = getSubdirFilePath("PackageInfo");
	
	pkgInfoFile.reset(m_archive->openFile(path));
	if (!pkgInfoFile)
		throw std::runtime_error(path + " not found in .pkg");
	
	return std::make_shared<PackageInfoXml>(pkgInfoFile);
}

// A package that names a system volume group install location is installed there, not at its install location, when
// the target is the startup volume: the contents of /System that such a package brings end up under /Library/Apple.
std::string Installer::effectiveInstallLocation() const
{
	std::string target = m_target;
	while (target.length() > 1 && target.back() == '/')
		target.pop_back();

	if (target == "/")
	{
		std::string location = m_pkgInfo->systemVolumeGroupInstallLocation();
		if (!location.empty())
			return location;
	}
	return m_pkgInfo->installLocation();
}

std::string Installer::getInstallLocation()
{
	std::string path, installLocation;
	
	path = m_target;
	if (path[path.length()-1] != '/') path += '/';
	
	installLocation = effectiveInstallLocation();
	if (installLocation != "/")
		path += installLocation;
	if (path[path.length()-1] != '/') path += '/';
	
	return path;
}

void Installer::mkParentDirs(const char *fileName, mode_t mode)
{
	// Create directories so that it's possible to create the specified file,
	// in a manner similiar to `mkdir -p`

	char *path = strdup(fileName);

	for (char *pos = path; pos != nullptr; pos = strchr(pos + 1, '/'))
	{
		if (pos == path)
			continue;

		*pos = '\0';

		if (::mkdir(path, mode) != 0)
		{
			if (errno != EEXIST)
			{
				std::stringstream ss;
				ss << "Cannot mkdir " << path << ": " << strerror(errno);
				throw std::runtime_error(ss.str());
			}
		}

		*pos = '/';
	}

	free(path);
}

namespace
{
	// A "._name" payload member: AppleDouble data, the extended attributes, Finder info, resource fork and ACL
	// of "name". It is extracted under a temporary name and unpacked onto "name" once the whole archive is read.
	struct AppleDoubleMember
	{
		std::string extracted, path, target;
	};

	struct AppleDoubleMembers : std::vector<AppleDoubleMember>
	{
		// Nothing is left behind if the payload turns out to be damaged
		~AppleDoubleMembers()
		{
			for (const AppleDoubleMember& member : *this)
				::unlink(member.extracted.c_str());
		}
	};
}

void Installer::extractPayload(const char* payloadFileName, std::string destinationDir)
{
	std::string path, name;
	std::shared_ptr<Reader> cpioFile;
	std::unique_ptr<CPIOArchive> cpio;
	struct stat st;
	
	path = getSubdirFilePath(payloadFileName);
	
	cpioFile.reset(m_archive->openFile(path));

	if (!cpioFile)
		return; // Not an error - packages don't need to have a Payload

	if (GzipReader::isGzip(cpioFile))
		cpioFile.reset(new GzipReader(cpioFile));
	else if (PbzxReader::isPbzx(cpioFile))
		cpioFile.reset(new PbzxReader(cpioFile));
	
	cpio.reset(new CPIOArchive(cpioFile));
	
	AppleDoubleMembers appleDouble;
	std::set<std::string> attributeTargets; // the files and directories this archive holds
	
	if (destinationDir[destinationDir.length()-1] != '/')
		destinationDir += '/';
	
	while (cpio->next(name, st, cpioFile))
	{
		// The final path is a concatenation of target, pkgInfo->installLocation()
		// and name.
		if (!isSafeArchivePath(name))
			throw std::runtime_error("Refusing to install payload entry outside the destination: " + name);

		path = destinationDir + name;
		
		// "dir/" and "dir/." name dir itself, which gets the entry's mode, not a parent's
		while (S_ISDIR(st.st_mode) && ((path.length() > 1 && path.back() == '/')
				|| (path.length() > 2 && path.compare(path.length() - 2, 2, "/.") == 0)))
			path.pop_back();
		
		// Not the entry's mode: a file's would leave the directory without search permission
		mkParentDirs(path.c_str(), 0755);

#ifdef __APPLE__
		const size_t base = path.rfind('/') + 1;
		if (S_ISREG(st.st_mode) && path.length() > base + 2 && path.compare(base, 2, "._") == 0)
		{
			std::string temporary = path.substr(0, base) + ".appledouble.XXXXXX";
			int fd = ::mkstemp(&temporary[0]);

			if (fd == -1)
				throw std::runtime_error("Cannot create a temporary file for " + path + ": " + strerror(errno));
			::close(fd);
			appleDouble.push_back({ temporary, path, path.substr(0, base) + path.substr(base + 2) });
			extractFile(cpioFile, temporary.c_str(), &st);
			continue;
		}
#endif
		// A symbolic link gets no attributes, neither itself nor what it points to
		if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))
			attributeTargets.insert(path);

		if (S_ISDIR(st.st_mode))
		{
			if (::mkdir(path.c_str(), st.st_mode & 0777) == 0)
			{
				// Only directories created by this package get its ownership;
				// pre-existing ones (/usr, /Applications...) are left alone.
				applyOwner(path.c_str(), st, -1);
			}
			else if (errno != EEXIST)
			{
				std::stringstream ss;
				ss << "Cannot mkdir " << path << ": " << strerror(errno);
				throw std::runtime_error(ss.str());
			}
		}
		else if (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode))
		{
			warn("not installing a device node " + path);
		}
		else if (S_ISLNK(st.st_mode))
		{
			// The link target is the entry's data; it is not limited in length.
			std::string target(st.st_size, '\0');
			
			if (st.st_size == 0 || cpioFile->read(&target[0], st.st_size, 0) != st.st_size)
				throw std::runtime_error("Cannot read the symlink target of " + path);
			
			::unlink(path.c_str());
			if (::symlink(target.c_str(), path.c_str()) != 0)
			{
				std::stringstream ss;
				ss << "Cannot create symlink " << path << ": " << strerror(errno);
				throw std::runtime_error(ss.str());
			}
			applyOwner(path.c_str(), st, AT_SYMLINK_NOFOLLOW);
			applyMtime(path.c_str(), st, AT_SYMLINK_NOFOLLOW);
		}
		else
		{
			extractFile(cpioFile, path.c_str(), &st);
			applyMtime(path.c_str(), st, 0);
		}
	}

#ifdef __APPLE__
	for (const AppleDoubleMember& member : appleDouble)
	{
		// QUIRK: a "._name" member without a "name" in the same archive is not installed, and one that cannot be
		// unpacked is installed as "._name__". Observed black-box on macOS 26.7.3 with our own packages
		// (pkgutil --expand-full and ditto -x agree). Test: tests/appledouble.sh
		if (!attributeTargets.count(member.target))
			continue;
		if (::copyfile(member.extracted.c_str(), member.target.c_str(), nullptr,
				COPYFILE_UNPACK | COPYFILE_XATTR | COPYFILE_ACL | COPYFILE_NOFOLLOW) != 0)
		{
			warn("cannot unpack " + member.path + ": " + strerror(errno));
			if (::rename(member.extracted.c_str(), (member.path + "__").c_str()) != 0)
				throw std::runtime_error("Cannot create " + member.path + "__: " + strerror(errno));
		}
	}
#endif
}

bool Installer::isSafeArchivePath(const std::string& name)
{
	// A payload entry is relative to the destination directory, so no
	// component may climb out of it.
	size_t pos = 0;
	
	while (pos <= name.length())
	{
		size_t end = name.find('/', pos);
		if (end == std::string::npos)
			end = name.length();
		if (name.compare(pos, end - pos, "..") == 0)
			return false;
		pos = end + 1;
	}
	return true;
}

void Installer::applyOwner(const char* path, const struct stat& st, int flags)
{
	// Changing ownership is only possible for root; a normal user keeps the
	// files it extracts.
	if (geteuid() != 0)
		return;
	if (::fchownat(AT_FDCWD, path, st.st_uid, st.st_gid, flags) != 0)
		warn("cannot set the owner of " + std::string(path) + ": " + strerror(errno));
}

void Installer::applyMtime(const char* path, const struct stat& st, int flags)
{
	struct timespec times[2];
	
	times[0].tv_sec = times[1].tv_sec = st.st_mtime;
	times[0].tv_nsec = times[1].tv_nsec = 0;
	::utimensat(AT_FDCWD, path, times, flags);
}

void Installer::extractFile(std::shared_ptr<Reader> reader, const char* dest, const struct stat* st)
{
	std::unique_ptr<char[]> buf(new char[4096]);
	uint64_t length, done = 0;
	int fd;

	::unlink(dest);

	// O_EXCL|O_NOFOLLOW: never write through a link that appeared at this path
	fd = ::open(dest, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW, 0600);
	if (fd == -1)
	{
		std::stringstream ss;
		ss << "Cannot create file " << dest << ": " << strerror(errno);
		throw std::runtime_error(ss.str());
	}

	length = reader->length();
	while (done < length)
	{
		int rd, wr;
		int32_t toread;

		toread = std::min<uint64_t>(4096, length-done);
		rd = reader->read(buf.get(), toread, done);

		if (rd != toread)
			throw std::runtime_error("Short read in extractFile");

		wr = ::write(fd, buf.get(), rd);
		if (wr != rd)
		{
			std::stringstream ss;
			ss << "Cannot write file " << dest << ": " << strerror(errno);
			throw std::runtime_error(ss.str());
		}

		done += rd;
	}

	if (st != nullptr)
	{
		// The owner goes first: changing it clears setuid/setgid bits.
		if (geteuid() == 0 && ::fchown(fd, st->st_uid, st->st_gid) != 0)
			warn("cannot set the owner of " + std::string(dest) + ": " + strerror(errno));
		::fchmod(fd, st->st_mode & 07777);
	}

	::close(fd);
}

static std::string concatPaths(std::string p1, std::string p2)
{
	std::string joined = p1 + "/" + p2;
	size_t pos = 0;
	
	while ((pos = joined.find("//", pos)) != std::string::npos)
	{
		joined.replace(pos, 2, "/");
	}
	
	return joined;
}

void Installer::runInstallStepScript(const char* scriptName, const char* fallbackName)
{
	std::string script;
	int exitCode;
	
	script = m_pkgInfo->script(scriptName);
	// Flat packages only have preinstall and postinstall, which also run on upgrades.
	// A bundle has preupgrade and postupgrade for upgrades.
	if (script.empty() && fallbackName && !m_bundle)
		script = m_pkgInfo->script(fallbackName);
		
	if (!script.empty())
	{
		exitCode = runScript(script.c_str(), m_scriptsTempDir.c_str(), m_installLocation.c_str());
		if (exitCode != 0)
			throwScriptExitCode(exitCode);
	}
}

int Installer::installPayload(const char* subdir)
{
	std::string identifier, bomPath;
	char scriptsDir[] = "/tmp/installerXXXXXX";
	ReceiptsDb::InstalledPackageInfo installedPackageInfo;
	bool isUpgrade = false;
	std::shared_ptr<Reader> bomFile;

	m_subdir = subdir;
	
	m_pkgInfo = loadPackageInfo();
	identifier = m_pkgInfo->identifier();
	m_installLocation = effectiveInstallLocation();
	// Before this package's scripts, not only when its receipt is first looked up
	if (!ReceiptsDb::isValidIdentifier(identifier))
		throw std::runtime_error("Invalid package identifier: " + identifier);
	// Also the receipt's prefix, which uninstalling removes files under
	if (!isSafeArchivePath(m_installLocation))
		throw std::runtime_error("Refusing an install location outside the target: " + m_installLocation);
	
	info("Installing package " + identifier + " version " + m_pkgInfo->version()
			+ " (" + std::to_string(m_pkgInfo->installKBytes()) + " KB)");
	phase("Installing package...", 10);
	
	if (m_archive->containsFile(getSubdirFilePath("Scripts")) || (m_bundle && !m_bundle->scriptsDirectory().empty()))
	{
		if (!mkdtemp(scriptsDir))
			throw std::runtime_error("Cannot create temporary directory for scripts");
		m_scriptsTempDir = scriptsDir;
		
		// The scripts of a flat package are extracted; those of a bundle run where they are
		if (m_bundle)
			m_scriptsDir = m_bundle->scriptsDirectory();
		else
		{
			extractPayload("Scripts", scriptsDir);
			m_scriptsDir = scriptsDir;
		}
		chdir(m_scriptsDir.c_str());
		
		// TODO: InstallationCheck and VolumeCheck scripts
		// http://s.sudre.free.fr/Stuff/PackageMaker_Howto.html

		phase("Running installer actions (preflight)...", 20);
		
		runInstallStepScript(PackageInfoXml::SCRIPT_PREFLIGHT);
	}
	else
		scriptsDir[0] = 0; // no scripts
	
	if (ReceiptsDb::getInstalledPackageInfo(m_pkgInfo->identifier().c_str(), installedPackageInfo))
	{
		info("Uninstalling previous version " + installedPackageInfo.version);
		phase("Uninstalling previous version...", -1);
		
		// uninstall
		auto bom = ReceiptsDb::getInstalledPackageBOM(m_pkgInfo->identifier().c_str());
		if (bom)
		{
			uninstall(bom,
					installedPackageInfo.prefixPath.c_str());
		}
		isUpgrade = true;
	}
	
	if (scriptsDir[0] != 0)
	{
		phase("Running installer actions (preinstall)...", -1);

		// run preinstall script
		if (isUpgrade)
			runInstallStepScript(PackageInfoXml::SCRIPT_PREUPGRADE, PackageInfoXml::SCRIPT_PREINSTALL);
		else
			runInstallStepScript(PackageInfoXml::SCRIPT_PREINSTALL);
	}

	info("Extracting files");
	phase("Extracting files...", 50);
	extractPayload("Payload", getInstallLocation());
	
	if (scriptsDir[0] != 0)
	{
		phase("Running installer actions (postinstall)...", 80);

		// run postinstall script
		if (isUpgrade)
			runInstallStepScript(PackageInfoXml::SCRIPT_POSTUPGRADE, PackageInfoXml::SCRIPT_POSTINSTALL);
		else
			runInstallStepScript(PackageInfoXml::SCRIPT_POSTINSTALL);
		runInstallStepScript(PackageInfoXml::SCRIPT_POSTFLIGHT);
		
		// cleanup
		removeDirectory(scriptsDir);
	}

	phase("Finishing the installation...", 90);
	
	// QUIRK: a flat package without a payload leaves no receipt, and an existing one stays as it is.
	// Not documented. Evidence: black-box observation on macOS 15.8.3 (tier 2).
	// Test: tests/nopayload-package.sh
	if (!m_bundle && !m_archive->containsFile(getSubdirFilePath("Payload")) && !m_archive->containsFile(getSubdirFilePath("Bom")))
	{
		phase("The software was successfully installed.", 100);
		return 0;
	}

	// Write a plist about installed package
	installedPackageInfo.identifier = identifier;
	installedPackageInfo.installDate = CFAbsoluteTimeGetCurrent();
	installedPackageInfo.installProcessName = "installer";
	installedPackageInfo.packageFileName = getPackageName();
	installedPackageInfo.prefixPath = concatPaths(m_target, m_installLocation);
	installedPackageInfo.version = m_pkgInfo->version();
	installedPackageInfo.groups = m_pkgInfo->groups();
	
	ReceiptsDb::putInstalledPackageInfo(identifier.c_str(), installedPackageInfo);
	
	// Copy BOM file
	bomPath = ReceiptsDb::getInstalledPackageBOMPath(identifier.c_str());
	bomFile.reset(m_archive->openFile(getSubdirFilePath("Bom")));
	if (bomFile)
		extractFile(bomFile, bomPath.c_str());

	phase("The software was successfully installed.", 100);

	return 0;
}

const char* Installer::getPackageName()
{
	if (m_subdir[0])
		return m_subdir;
	else
	{
		const char* p;
		
		p = strrchr(m_pkg, '/');
		if (p != nullptr)
			return p+1;
		else
			return m_pkg;
	}
}

void Installer::throwScriptExitCode(int exitCode)
{
	std::stringstream ss;
	ss << "The script has terminated with exit code " << exitCode;
	throw std::runtime_error(ss.str());
}

void Installer::uninstall(std::shared_ptr<BOMStore> bom, const char* prefix)
{
	Uninstaller u(bom, prefix);
	u.uninstall();
}

void Installer::removeDirectory(const char* dir)
{
	DIR* d;
	struct dirent* ent;
	
	d = opendir(dir);
	if (!d)
		return;
	
	while ((ent = readdir(d)) != nullptr)
	{
		std::string file;
		
		if (strcmp(ent->d_name, "..") == 0 || strcmp(ent->d_name, ".") == 0)
			continue;
			
		file = dir;
		file += '/';
		file += ent->d_name;
		
		if (ent->d_type == DT_DIR)
			removeDirectory(file.c_str());
		else
			unlink(file.c_str());
	}
	
	closedir(d);
	rmdir(dir);
}

int Installer::runScript(const char* scriptName, const char* scriptTempDir, const char* installLocation)
{
	int pipes[2];
	if (pipe(pipes) != 0)
		throw std::runtime_error("Cannot open launch pipe for " + std::string(scriptName));

	pid_t pid = fork();
	if (pid == 0)
	{
		close(pipes[0]);
		fcntl(pipes[1], F_SETFD, FD_CLOEXEC);

		setenv("COMMAND_LINE_INSTALL", "1", 1);
		setenv("PACKAGE_PATH", m_pkg, 1);
		setenv("DSTVOLUME", m_target.c_str(), 1);
		setenv("DSTROOT", installLocation, 1);
		setenv("INSTALLER_TEMP", scriptTempDir, 1);
		setenv("TMPDIR", scriptTempDir, 1);

		execl(scriptName, scriptName, m_pkg, installLocation, m_target.c_str(), nullptr);

		int launchError = errno;
		write(pipes[1], &launchError, sizeof(launchError));
		_exit(127);
	}

	close(pipes[1]);
	if (pid < 0)
	{
		close(pipes[0]);
		throw std::runtime_error("Cannot start script " + std::string(scriptName));
	}

	int launchError = 0, exitCode;
	if (!collectScriptResult(pid, pipes[0], launchError, exitCode))
		throw std::runtime_error("Cannot collect result for script " + std::string(scriptName));
	if (launchError != 0)
		throw std::runtime_error("Cannot run script " + std::string(scriptName) + ": " + strerror(launchError));
	return exitCode;
}
