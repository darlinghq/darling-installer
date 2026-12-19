// Copyright (C) 2026 Lubos Dolezel
//
// The installer engine as a library: what installer(8), the Installer application and PackageKit's install
// requests share.
#ifndef INSTALLERENGINE_H
#define INSTALLERENGINE_H
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// A line of the installation log (what installer(8) prints after "installer: "), or a progress phase
typedef void (*DarlingInstallerLog)(const char* text, void* context);

// Installs the package at pkgPath (a flat or a bundle package; a metapackage installs its subpackages) onto
// target, a directory or the domain LocalSystem, as installer -pkg PKG -target TARGET does. The package's
// scripts run with the rights of the caller. Programs a package asks to run from its Resources are run.
// Returns 0 on success. On failure returns 1 and, when errorBuffer is not NULL, stores the message in it
// (truncated, always terminated). log may be NULL.
int DarlingInstallerInstall(const char* pkgPath, const char* target, DarlingInstallerLog log, void* context,
		char* errorBuffer, size_t errorBufferSize);

#ifdef __cplusplus
}
#endif
#endif
