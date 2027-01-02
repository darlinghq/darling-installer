/*
 * Copyright (C) 2027 Lubos Dolezel
 */
#include "ExtractionDirectory.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <unistd.h>

static void fail(const std::string& what, const std::string& name)
{
	throw std::runtime_error(what + " " + name + ": " + strerror(errno));
}

ExtractionDirectory::ExtractionDirectory(const std::string& path)
	: m_fd(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC))
{
	if (m_fd == -1)
		fail("Cannot open directory", path);
}

ExtractionDirectory::~ExtractionDirectory()
{
	::close(m_fd);
}

ExtractionDirectory::Leaf::~Leaf()
{
	if (directory != -1)
		::close(directory);
}

std::string ExtractionDirectory::normalize(const std::string& name)
{
	std::string result;

	for (size_t pos = 0; pos <= name.length(); )
	{
		size_t end = name.find('/', pos);
		if (end == std::string::npos)
			end = name.length();
		const std::string component = name.substr(pos, end - pos);
		if (component == "..")
			throw std::runtime_error("Refusing an archive entry outside the destination: " + name);
		if (!component.empty() && component != ".")
			result += (result.empty() ? "" : "/") + component;
		pos = end + 1;
	}
	return result;
}

// Finds the directory the last component is in. Archives usually list directories before what is in them, but they do
// not have to, so missing ones can be created.
void ExtractionDirectory::locate(const std::string& name, Leaf& leaf, bool create)
{
	const std::string path = normalize(name);
	size_t pos = 0, end;

	if (path.empty())
		throw std::runtime_error("An archive entry has no name");
	leaf.directory = ::fcntl(m_fd, F_DUPFD_CLOEXEC, 0);
	if (leaf.directory == -1)
		fail("Cannot open the directory of", path);

	while ((end = path.find('/', pos)) != std::string::npos)
	{
		const std::string component = path.substr(pos, end - pos);
		if (create && ::mkdirat(leaf.directory, component.c_str(), 0755) != 0 && errno != EEXIST)
			fail("Cannot create the directory of", path);
		const int next = ::openat(leaf.directory, component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next == -1)
			fail("Cannot open the directory of", path);
		::close(leaf.directory);
		leaf.directory = next;
		pos = end + 1;
	}
	leaf.name = path.substr(pos);
}

int ExtractionDirectory::createFile(const std::string& name, mode_t mode)
{
	Leaf leaf;
	locate(name, leaf, true);
	::unlinkat(leaf.directory, leaf.name.c_str(), 0);
	const int fd = ::openat(leaf.directory, leaf.name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
	if (fd == -1)
		fail("Cannot create file", name);
	return fd;
}

void ExtractionDirectory::createDirectory(const std::string& name)
{
	struct stat st;

	if (normalize(name).empty())
		return;
	Leaf leaf;
	locate(name, leaf, true);
	if (::mkdirat(leaf.directory, leaf.name.c_str(), 0755) == 0)
		return;
	if (errno == EEXIST && ::fstatat(leaf.directory, leaf.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode))
		errno = ENOTDIR;
	else if (errno == EEXIST)
		return;
	fail("Cannot create directory", name);
}

void ExtractionDirectory::createSymlink(const std::string& name, const std::string& target)
{
	Leaf leaf;
	locate(name, leaf, true);
	::unlinkat(leaf.directory, leaf.name.c_str(), 0);
	if (::symlinkat(target.c_str(), leaf.directory, leaf.name.c_str()) != 0)
		fail("Cannot create symbolic link", name);
}

int ExtractionDirectory::open(const std::string& name)
{
	if (normalize(name).empty())
		return ::fcntl(m_fd, F_DUPFD_CLOEXEC, 0);
	Leaf leaf;
	locate(name, leaf, false);
	// O_NONBLOCK: a pipe with this name must not block
	const int fd = ::openat(leaf.directory, leaf.name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd == -1)
		fail("Cannot open", name);
	return fd;
}

void ExtractionDirectory::rename(const std::string& from, const std::string& to)
{
	Leaf source, destination;
	locate(from, source, false);
	locate(to, destination, true);
	if (::renameat(source.directory, source.name.c_str(), destination.directory, destination.name.c_str()) != 0)
		fail("Cannot create", to);
}

void ExtractionDirectory::remove(const std::string& name)
{
	Leaf leaf;
	locate(name, leaf, false);
	if (::unlinkat(leaf.directory, leaf.name.c_str(), 0) != 0 && errno != ENOENT)
		fail("Cannot remove", name);
}

void ExtractionDirectory::setAttributes(const std::string& name, const struct stat& st)
{
	struct timespec times[2];
	times[0].tv_sec = times[1].tv_sec = st.st_mtime;
	times[0].tv_nsec = times[1].tv_nsec = 0;

	if (S_ISLNK(st.st_mode))
	{
		Leaf leaf;
		locate(name, leaf, false);
		if (::geteuid() == 0)
			::fchownat(leaf.directory, leaf.name.c_str(), st.st_uid, st.st_gid, AT_SYMLINK_NOFOLLOW);
		::utimensat(leaf.directory, leaf.name.c_str(), times, AT_SYMLINK_NOFOLLOW);
		return;
	}

	const int fd = open(name);
	mode_t mode = st.st_mode & 0777;
	// Set-user-ID and the like only mean something together with the owner
	if (::geteuid() == 0 && ::fchown(fd, st.st_uid, st.st_gid) == 0)
		mode = st.st_mode & 07777;
	::fchmod(fd, mode);
	::futimens(fd, times);
	::close(fd);
}
