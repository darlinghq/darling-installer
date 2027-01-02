/*
 * Copyright (C) 2027 Lubos Dolezel
 */
#include "FlatPackage.h"
#include "ExtractionDirectory.h"
#include "archive/CPIOArchive.h"
#include "archive/FileReader.h"
#include "archive/GzipReader.h"
#include "archive/PbzxReader.h"
#include "archive/XARArchive.h"
#include "archive/cpio_odc.h"
#include <algorithm>
#include <cerrno>
#include <copyfile.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <xar/xar.h>
#include <zlib.h>

namespace
{
	struct XarCloser
	{
		void operator()(const struct __xar_t* x) const { xar_close(x); }
	};
	// Reading goes through libxar, which checks the table of contents against its checksum and says on the
	// standard error stream what is wrong
	typedef std::unique_ptr<const struct __xar_t, XarCloser> Xar;

	struct FileDescriptor
	{
		explicit FileDescriptor(int value) : fd(value) {}
		~FileDescriptor() { if (fd != -1) ::close(fd); }
		FileDescriptor(const FileDescriptor&) = delete;
		FileDescriptor& operator=(const FileDescriptor&) = delete;
		const int fd;
	};

	// Removed again when it goes out of scope
	struct TemporaryFile
	{
		TemporaryFile()
		{
			const char* directory = ::getenv("TMPDIR");
			path = std::string(directory && *directory ? directory : "/tmp") + "/pkgutil.XXXXXX";
			fd = ::mkstemp(&path[0]);
			if (fd == -1)
				throw std::runtime_error("Cannot create a temporary file: " + std::string(strerror(errno)));
		}
		~TemporaryFile()
		{
			if (fd != -1)
				::close(fd);
			::unlink(path.c_str());
		}
		TemporaryFile(const TemporaryFile&) = delete;
		TemporaryFile& operator=(const TemporaryFile&) = delete;
		std::string path;
		int fd;
	};
}

static void writeAll(int fd, const char* data, size_t length)
{
	while (length > 0)
	{
		const ssize_t written = ::write(fd, data, length);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0)
			throw std::runtime_error("Cannot write a file: " + std::string(strerror(errno)));
		data += written;
		length -= written;
	}
}

static const char* property(xar_file_t file, const char* name)
{
	const char* value = nullptr;
	return xar_prop_get(file, name, &value) == 0 && value ? value : "";
}

static std::string pathOf(xar_file_t file)
{
	std::unique_ptr<char, void (*)(void*)> path(xar_get_path(file), ::free);
	return path ? path.get() : "";
}

static std::string lastComponent(const std::string& path)
{
	return path.substr(path.rfind('/') + 1);
}

static std::string besides(const std::string& path, const char* name)
{
	const size_t slash = path.rfind('/');
	return (slash == std::string::npos ? "" : path.substr(0, slash + 1)) + name;
}

static std::vector<xar_file_t> filesOf(const Xar& archive)
{
	std::vector<xar_file_t> files;
	xar_iter_t iterator = xar_iter_new();

	for (xar_file_t f = xar_file_first(archive.get(), iterator); f; f = xar_file_next(iterator))
		files.push_back(f);
	xar_iter_free(iterator);
	return files;
}

// Whether the data were read completely and match their checksum
static bool extractData(const Xar& archive, xar_file_t file, int fd)
{
	xar_stream stream;
	char buffer[65536];
	uint64_t done = 0;
	int32_t status;

	if (strtoull(property(file, "data/length"), nullptr, 10) == 0)
		return true;
	memset(&stream, 0, sizeof(stream));
	if (xar_extract_tostream_init(archive.get(), file, &stream) != XAR_STREAM_OK)
		return false;
	do
	{
		stream.next_out = buffer;
		stream.avail_out = sizeof(buffer);
		status = xar_extract_tostream(&stream);
		if (status != XAR_STREAM_ERR)
		{
			writeAll(fd, buffer, sizeof(buffer) - stream.avail_out);
			done += sizeof(buffer) - stream.avail_out;
		}
	}
	while (status == XAR_STREAM_OK);
	// The size also shows a truncated archive whose files have no checksum
	return xar_extract_tostream_end(&stream) == XAR_STREAM_OK && status == XAR_STREAM_END
			&& done == strtoull(property(file, "data/size"), nullptr, 10);
}

// A regular file, or one of several names of it, of which only the first has the data
static xar_file_t dataOwner(const std::vector<xar_file_t>& files, xar_file_t file)
{
	const std::string type = property(file, "type");
	if (type == "file")
		return file;
	if (type != "hardlink")
		return nullptr;

	const char* link = xar_attr_get(file, "type", "link");
	if (!link)
		return nullptr;
	if (strcmp(link, "original") == 0)
		return file;
	for (xar_file_t other : files)
	{
		const char* id = xar_attr_get(other, nullptr, "id");
		if (other != file && id && strcmp(id, link) == 0)
			return other;
	}
	return nullptr;
}

static std::shared_ptr<Reader> decompressed(std::shared_ptr<Reader> reader)
{
	if (GzipReader::isGzip(reader))
		return std::make_shared<GzipReader>(reader);
	if (PbzxReader::isPbzx(reader))
		return std::make_shared<PbzxReader>(reader);
	return reader;
}

static bool isCpio(std::shared_ptr<Reader> reader)
{
	char magic[6];
	return reader->read(magic, sizeof(magic), 0) == sizeof(magic) && memcmp(magic, CPIO_ODC_MAGIC, sizeof(magic)) == 0;
}

static void copyData(Reader& reader, uint64_t size, int fd)
{
	char buffer[65536];

	for (uint64_t done = 0; done < size; )
	{
		const int32_t count = reader.read(buffer, std::min<uint64_t>(sizeof(buffer), size - done), done);
		if (count <= 0)
			throw std::runtime_error("The archive ends inside a file");
		writeAll(fd, buffer, count);
		done += count;
	}
}

// Replaces an archive, Scripts or Payload, by a directory with its contents
static void unpackInPlace(ExtractionDirectory& root, const std::string& archive)
{
	struct AppleDouble { std::string extracted, path, target; };

	std::shared_ptr<Reader> file = std::make_shared<FileReader>(root.open(archive));
	if (!GzipReader::isGzip(file) && !PbzxReader::isPbzx(file) && !isCpio(file))
		return;
	root.remove(archive);
	root.createDirectory(archive);

	CPIOArchive cpio(decompressed(file));
	std::string name;
	struct stat st;
	std::shared_ptr<Reader> data;
	std::map<std::string, struct stat> directories;
	std::set<std::string> attributeTargets;
	std::vector<AppleDouble> appleDouble;

	while (cpio.next(name, st, data))
	{
		const std::string inside = ExtractionDirectory::normalize(name);
		const std::string path = inside.empty() ? archive : archive + "/" + inside;
		const std::string leaf = lastComponent(inside);

		if (inside.empty() && !S_ISDIR(st.st_mode))
			throw std::runtime_error("An archive entry has no name");
		if (S_ISDIR(st.st_mode))
		{
			root.createDirectory(path);
			// Later, so that one without write permission can be filled
			directories[path] = st;
			attributeTargets.insert(path);
		}
		else if (S_ISLNK(st.st_mode))
		{
			if (st.st_size <= 0 || st.st_size > 65536)
				throw std::runtime_error("Cannot read the target of the symbolic link " + name);
			std::string target(st.st_size, '\0');
			if (data->read(&target[0], st.st_size, 0) != st.st_size)
				throw std::runtime_error("Cannot read the target of the symbolic link " + name);
			root.createSymlink(path, target);
			root.setAttributes(path, st);
		}
		else if (S_ISREG(st.st_mode) && leaf.length() > 2 && leaf.compare(0, 2, "._") == 0)
		{
			// AppleDouble data: the extended attributes of the file without the "._"
			const std::string extracted = besides(path, ".appledouble.") + std::to_string(appleDouble.size());
			FileDescriptor out(root.createFile(extracted, 0600));
			appleDouble.push_back({ extracted, path, besides(path, leaf.c_str() + 2) });
			copyData(*data, st.st_size, out.fd);
		}
		else if (S_ISREG(st.st_mode))
		{
			FileDescriptor out(root.createFile(path, 0600));
			copyData(*data, st.st_size, out.fd);
			root.setAttributes(path, st);
			attributeTargets.insert(path);
		}
		else
			std::cerr << "Not extracting a special file: " << name << std::endl;
	}

	for (const AppleDouble& member : appleDouble)
	{
		// QUIRK: what has no file of its own in the archive is dropped, and what is not AppleDouble data is kept as
		// "._name__". The same as in Installer::extractPayload(), observed black-box on macOS 26.7.3 with our own
		// packages (pkgutil --expand-full). Test: tests/pkgutil-expand.sh
		if (!attributeTargets.count(member.target))
		{
			root.remove(member.extracted);
			continue;
		}
		FileDescriptor from(root.open(member.extracted)), to(root.open(member.target));
		if (::fcopyfile(from.fd, to.fd, nullptr, COPYFILE_UNPACK | COPYFILE_XATTR | COPYFILE_ACL) == 0)
			root.remove(member.extracted);
		else
			root.rename(member.extracted, member.path + "__");
	}
	for (auto it = directories.rbegin(); it != directories.rend(); ++it)
		root.setAttributes(it->first, it->second);
}

void FlatPackage::expand(const std::string& package, const std::string& directory, bool full)
{
	Xar archive(xar_open(package.c_str(), READ));
	if (!archive)
		throw std::runtime_error((full ? "Could not open product archive: " : "Could not open package for expansion: ") + package);

	// Never into something that is there already
	if (::mkdir(directory.c_str(), 0755) != 0)
	{
		const int error = errno;
		if (full)
			throw std::runtime_error("Could not unarchive " + package + " (" + strerror(error) + ")");
		throw std::runtime_error("Error encountered while creating " + directory + ". Error " + std::to_string(error) + ": " + strerror(error));
	}

	ExtractionDirectory root(directory);
	const std::vector<xar_file_t> files = filesOf(archive);
	std::vector<std::pair<std::string, mode_t>> directories;
	std::set<std::string> extracted;

	for (xar_file_t file : files)
	{
		const std::string path = pathOf(file), type = property(file, "type");
		const mode_t mode = strtoul(property(file, "mode"), nullptr, 8) & 0777;
		const std::string problem = full ? "Could not unarchive " + package + " (archive verify failed)"
				: "Problem extracting file from package: " + directory + "/" + path;
		try
		{
			if (type == "directory")
			{
				root.createDirectory(path);
				directories.push_back({ path, mode });
			}
			else if (type == "symlink")
				root.createSymlink(path, property(file, "link"));
			else
			{
				xar_file_t owner = dataOwner(files, file);
				if (!owner)
					throw std::runtime_error("not a file");
				FileDescriptor out(root.createFile(path, 0600));
				if (!extractData(archive, owner, out.fd))
				{
					root.remove(path);
					throw std::runtime_error("damaged");
				}
				::fchmod(out.fd, *property(file, "mode") ? mode : 0644);
				extracted.insert(ExtractionDirectory::normalize(path));
			}
		}
		catch (const std::exception&)
		{
			throw std::runtime_error(problem);
		}
	}

	for (const std::string& path : extracted)
	{
		const std::string name = lastComponent(path);
		if ((name == "Scripts" || (full && name == "Payload")) && extracted.count(besides(path, "PackageInfo")))
		{
			try
			{
				unpackInPlace(root, path);
			}
			catch (const std::exception& e)
			{
				throw std::runtime_error("Could not unarchive " + package + " (" + path + ": " + e.what() + ")");
			}
		}
	}
	for (auto it = directories.rbegin(); it != directories.rend(); ++it)
	{
		FileDescriptor made(root.open(it->first));
		::fchmod(made.fd, it->second);
	}
}

static std::vector<std::string> sortedNames(const std::string& directory)
{
	std::vector<std::string> names;
	DIR* dir = ::opendir(directory.c_str());
	if (!dir)
		throw std::runtime_error("Could not open directory: " + directory);
	while (struct dirent* entry = ::readdir(dir))
	{
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			names.push_back(entry->d_name);
	}
	::closedir(dir);
	std::sort(names.begin(), names.end());
	return names;
}

namespace
{
	// Writes a compressed cpio archive in the odc format of IEEE Std 1003.1, which Payload and Scripts are in
	class CpioWriter
	{
	public:
		explicit CpioWriter(int fd)
		{
			const int copy = ::dup(fd);
			m_out = copy == -1 ? nullptr : gzdopen(copy, "wb");
			if (!m_out)
				throw std::runtime_error("Cannot write an archive");
		}
		~CpioWriter()
		{
			if (m_out)
				gzclose(m_out);
		}
		CpioWriter(const CpioWriter&) = delete;
		CpioWriter& operator=(const CpioWriter&) = delete;

		void addTree(const std::string& path, const std::string& name)
		{
			struct stat st;
			if (::lstat(path.c_str(), &st) != 0)
				throw std::runtime_error("Cannot read " + path + ": " + strerror(errno));
			if (S_ISLNK(st.st_mode))
			{
				std::string target(st.st_size + 1, '\0');
				const ssize_t length = ::readlink(path.c_str(), &target[0], target.size());
				if (length <= 0)
					throw std::runtime_error("Cannot read " + path);
				st.st_size = length;
				addHeader(name, st);
				write(target.data(), length);
			}
			else if (S_ISREG(st.st_mode))
			{
				addFile(path, name, st);
				addAttributes(path, name, st);
			}
			else if (S_ISDIR(st.st_mode))
			{
				st.st_size = 0;
				addHeader(name, st);
				if (name != ".")
					addAttributes(path, name, st);
				for (const std::string& child : sortedNames(path))
					addTree(path + "/" + child, name + "/" + child);
			}
			else
				std::cerr << "Not archiving a special file: " << path << std::endl;
		}

		void finish()
		{
			struct stat st;
			memset(&st, 0, sizeof(st));
			addHeader("TRAILER!!!", st);
			gzFile out = m_out;
			m_out = nullptr;
			if (gzclose(out) != Z_OK)
				throw std::runtime_error("Cannot write an archive");
		}

	private:
		void addFile(const std::string& path, const std::string& name, struct stat st)
		{
			FileReader reader(path);
			char buffer[65536];

			st.st_size = reader.length();
			addHeader(name, st);
			for (off_t done = 0; done < st.st_size; )
			{
				const int32_t count = reader.read(buffer, std::min<off_t>(sizeof(buffer), st.st_size - done), done);
				if (count <= 0)
					throw std::runtime_error("Cannot read " + path);
				write(buffer, count);
				done += count;
			}
		}

		// Extended attributes and the ACL become an AppleDouble file next to the file they belong to
		void addAttributes(const std::string& path, const std::string& name, const struct stat& st)
		{
			const copyfile_flags_t what = COPYFILE_XATTR | COPYFILE_ACL | COPYFILE_NOFOLLOW_SRC;
			if (::copyfile(path.c_str(), nullptr, nullptr, COPYFILE_CHECK | what) <= 0)
				return;
			TemporaryFile packed;
			if (::copyfile(path.c_str(), packed.path.c_str(), nullptr, COPYFILE_PACK | what) != 0)
				throw std::runtime_error("Cannot read the extended attributes of " + path + ": " + strerror(errno));
			struct stat attributes = st;
			attributes.st_mode = S_IFREG | (st.st_mode & 0666);
			addFile(packed.path, besides(name, "._") + lastComponent(name), attributes);
		}

		void addHeader(const std::string& name, const struct stat& st)
		{
			char header[sizeof(cpio_odc_header) + 1];

			if (static_cast<uint64_t>(st.st_size) > 077777777777ULL || name.length() + 1 > 0777777)
				throw std::runtime_error("Too large for the archive: " + name);
			// Files are told apart by device and inode; both are made up, as no links are recorded
			snprintf(header, sizeof(header), "%s%06o%06o%06o%06o%06o%06o%06o%011llo%06o%011llo", CPIO_ODC_MAGIC,
					(m_count >> 18) & 0777777, m_count & 0777777, (unsigned) st.st_mode & 0177777,
					(unsigned) st.st_uid & 0777777, (unsigned) st.st_gid & 0777777, S_ISDIR(st.st_mode) ? 2 : 1, 0,
					(unsigned long long) st.st_mtime & 077777777777ULL, (unsigned) name.length() + 1,
					(unsigned long long) st.st_size);
			m_count++;
			write(header, sizeof(cpio_odc_header));
			write(name.c_str(), name.length() + 1);
		}

		void write(const char* data, size_t length)
		{
			if (length > 0 && gzwrite(m_out, data, length) != static_cast<int>(length))
				throw std::runtime_error("Cannot write an archive");
		}

		gzFile m_out;
		unsigned m_count = 1;
	};
}

static void addDirectory(const Xar& archive, xar_file_t parent, const std::string& directory, bool full)
{
	const std::vector<std::string> names = sortedNames(directory);
	const bool component = std::binary_search(names.begin(), names.end(), "PackageInfo");

	for (const std::string& name : names)
	{
		const std::string path = directory + "/" + name;
		struct stat st;
		xar_file_t added;

		if (::lstat(path.c_str(), &st) != 0)
			throw std::runtime_error("Error encountered while adding file to package: " + path);

		const bool packed = component && (name == "Scripts" || name == "Payload");
		// What is compressed already is stored
		xar_opt_set(archive.get(), XAR_OPT_COMPRESSION, packed ? XAR_OPT_VAL_NONE : XAR_OPT_VAL_BZIP);

		if (packed && S_ISDIR(st.st_mode) && (full || name == "Scripts"))
		{
			TemporaryFile temporary;
			CpioWriter writer(temporary.fd);
			writer.addTree(path, ".");
			writer.finish();
			::fchmod(temporary.fd, 0644);
			added = xar_add_frompath(archive.get(), parent, name.c_str(), temporary.path.c_str());
		}
		else
		{
			added = xar_add_frompath(archive.get(), parent, name.c_str(), path.c_str());
			if (added && S_ISDIR(st.st_mode))
				addDirectory(archive, added, path, full);
		}
		if (!added)
			throw std::runtime_error("Error encountered while adding file to package: " + path);
	}
}

void FlatPackage::flatten(const std::string& directory, const std::string& package, bool full)
{
	struct stat st;
	if (::stat(directory.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		throw std::runtime_error("Could not open directory: " + directory);

	Xar archive(xar_open(package.c_str(), WRITE));
	if (!archive)
		throw std::runtime_error("Could not open package for creation: " + package);
	try
	{
		addDirectory(archive, nullptr, directory, full);
	}
	catch (...)
	{
		archive.reset();
		::unlink(package.c_str());
		throw;
	}
	if (xar_close(archive.release()) != 0)
		throw std::runtime_error("Could not write package: " + package);
}

std::vector<std::string> FlatPackage::extractBoms(const std::string& package)
{
	Xar archive(xar_open(package.c_str(), READ));
	if (!archive)
		throw std::runtime_error("Could not open package to extract Bom: " + package);

	std::vector<std::string> boms;
	std::unique_ptr<ExtractionDirectory> root;
	std::string directory;

	for (xar_file_t file : filesOf(archive))
	{
		const std::string path = pathOf(file);
		if (lastComponent(path) != "Bom" || strcmp(property(file, "type"), "file") != 0)
			continue;
		if (!root)
		{
			std::string name = package;
			while (name.length() > 1 && name.back() == '/')
				name.pop_back();
			directory = "/tmp/" + lastComponent(name) + ".boms.XXXXXX";
			if (!::mkdtemp(&directory[0]))
				throw std::runtime_error("Cannot create a directory in /tmp: " + std::string(strerror(errno)));
			root.reset(new ExtractionDirectory(directory));
		}
		FileDescriptor out(root->createFile(path, 0644));
		if (!extractData(archive, file, out.fd))
			throw std::runtime_error("Problem extracting file from package: " + directory + "/" + path);
		boms.push_back(directory + "/" + ExtractionDirectory::normalize(path));
	}
	if (boms.empty())
		throw std::runtime_error("No Bom found in package: " + package);
	return boms;
}

void FlatPackage::listPayload(const std::string& package, const std::function<void (const std::string&)>& entry)
{
	struct stat st;
	// A package that is a directory has its files elsewhere; macOS prints nothing for one
	if (::stat(package.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
		return;
	if (!Xar(xar_open(package.c_str(), READ)))
		throw std::runtime_error("Could not open package to list files: " + package);

	try
	{
		XARArchive archive(std::make_shared<FileReader>(package));
		for (const std::string& path : archive.listFiles())
		{
			if (lastComponent(path) != "Payload")
				continue;
			std::shared_ptr<Reader> payload(archive.openFile(path)), data;
			if (!payload)
				throw std::runtime_error(path + " uses an unknown encoding");
			CPIOArchive cpio(decompressed(payload));
			std::string name;
			struct stat attributes;
			while (cpio.next(name, attributes, data))
				entry(name);
		}
	}
	catch (const std::exception& e)
	{
		throw std::runtime_error(std::string("Could not list files: ") + e.what());
	}
}
