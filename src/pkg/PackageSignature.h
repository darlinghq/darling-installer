/*
 * Copyright (C) 2027 Lubos Dolezel
 */
#ifndef PACKAGESIGNATURE_H
#define PACKAGESIGNATURE_H
#include <string>
#include <vector>

// The signature of a flat package or any other signed XAR archive, such as an .xip file
struct PackageSignature
{
	struct Certificate
	{
		std::string name;       // the subject's common name
		std::string sha256;     // 32 bytes
		double notBefore, notAfter; // CFAbsoluteTime
	};

	// Only when this is set is the package intact, signed, and signed by someone the system trusts
	bool trusted = false;
	std::string status;         // in the words of pkgutil(1)
	bool hasTimestamp = false;
	double timestamp = 0;       // CFAbsoluteTime, only from a timestamp authority the system trusts
	std::vector<Certificate> chain; // the signer first

	// Throws when the file cannot be read as an archive
	static PackageSignature check(const std::string& path);
};

#endif
