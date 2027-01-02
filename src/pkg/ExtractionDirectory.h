/*
 * Copyright (C) 2027 Lubos Dolezel
 */
#ifndef EXTRACTIONDIRECTORY_H
#define EXTRACTIONDIRECTORY_H
#include <string>
#include <map>
#include <set>
#include <sys/types.h>
#include <sys/stat.h>

// A directory an archive is unpacked into. Names come from the archive, so they are never given to the system as
// paths: every component is opened below the previous one and without following links. An entry can therefore
// neither leave the directory through ".." nor through a symbolic link that the archive placed there earlier.
class ExtractionDirectory
{
public:
	// Takes a directory that exists already
	explicit ExtractionDirectory(const std::string& path);
	~ExtractionDirectory();
	ExtractionDirectory(const ExtractionDirectory&) = delete;
	ExtractionDirectory& operator=(const ExtractionDirectory&) = delete;

	// "./a//b/" -> "a/b", "." -> ""; throws for a name with a ".." component
	static std::string normalize(const std::string& name);

	// A new, empty file, opened for writing. Anything but a directory that has this name already is replaced.
	int createFile(const std::string& name, mode_t mode);
	void createDirectory(const std::string& name);
	void createSymlink(const std::string& name, const std::string& target);

	// Opens what an entry made, for reading
	int open(const std::string& name);
	void rename(const std::string& from, const std::string& to);
	void remove(const std::string& name);

	// Owner (only when run by root), permissions and modification time of an entry
	void setAttributes(const std::string& name, const struct stat& st);

private:
	struct Leaf
	{
		~Leaf();
		int directory = -1;
		std::string name;
	};
	void locate(const std::string& name, Leaf& leaf, bool create);

	int m_fd;
};

#endif
