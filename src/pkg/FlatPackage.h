/*
 * Copyright (C) 2027 Lubos Dolezel
 */
#ifndef FLATPACKAGE_H
#define FLATPACKAGE_H
#include <functional>
#include <string>
#include <vector>

// The file commands of pkgutil(1). Errors are exceptions whose text is the message to print.
namespace FlatPackage
{
	// Expands a flat package into a directory that must not exist yet. The Scripts archive of every component becomes a
	// directory; with full, so does its Payload.
	void expand(const std::string& package, const std::string& directory, bool full);

	// The reverse of expand()
	void flatten(const std::string& directory, const std::string& package, bool full);

	// Extracts the bills of materials into a new directory in /tmp and returns where they are
	std::vector<std::string> extractBoms(const std::string& package);

	// Calls back with the name of every entry of every payload
	void listPayload(const std::string& package, const std::function<void (const std::string&)>& entry);
}

#endif
