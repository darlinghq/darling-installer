#ifndef RANDOMACCESSDIRECTORY_H
#define RANDOMACCESSDIRECTORY_H
#include "Reader.h"
#include <string>
#include <vector>

class RandomAccessDirectory
{
public:
	virtual ~RandomAccessDirectory() {}

	virtual Reader* openFile(const std::string& path) = 0;
	virtual std::vector<std::string> listFiles() = 0;
	virtual bool containsFile(const std::string& path) = 0;
	// The permission bits recorded for a file; false if there are none for it
	virtual bool fileMode(const std::string& path, unsigned& mode) = 0;
};

#endif

