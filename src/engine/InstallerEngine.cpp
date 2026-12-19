// Copyright (C) 2026 Lubos Dolezel
#include "InstallerEngine.h"
#include "pkg/Installer.h"
#include <cstring>
#include <exception>
#include <string>

namespace
{
	class EngineDelegate : public InstallerDelegate
	{
	public:
		EngineDelegate(DarlingInstallerLog log, void* context) : m_log(log), m_context(context) {}

		void message(Level level, const std::string& text) override
		{
			(void) level;
			if (m_log)
				m_log(text.c_str(), m_context);
		}
		// A request made through the library has no terminal to ask; the caller chose the package.
		bool confirmExternalProgram(const std::string& command) override
		{
			(void) command;
			return true;
		}
	private:
		DarlingInstallerLog m_log;
		void* m_context;
	};

	void setError(char* buffer, size_t size, const std::string& text)
	{
		if (buffer == nullptr || size == 0)
			return;
		size_t n = text.length() < size - 1 ? text.length() : size - 1;
		memcpy(buffer, text.data(), n);
		buffer[n] = '\0';
	}
}

extern "C" int DarlingInstallerInstall(const char* pkgPath, const char* target, DarlingInstallerLog log, void* context,
		char* errorBuffer, size_t errorBufferSize)
{
	if (errorBuffer != nullptr && errorBufferSize > 0)
		errorBuffer[0] = '\0';
	if (pkgPath == nullptr || target == nullptr)
	{
		setError(errorBuffer, errorBufferSize, "a package and a target are required");
		return 1;
	}

	try
	{
		Installer installer(pkgPath, target);
		EngineDelegate delegate(log, context);

		installer.setDelegate(&delegate);
		installer.installPackage();
		return 0;
	}
	catch (const std::exception& e)
	{
		setError(errorBuffer, errorBufferSize, e.what());
		return 1;
	}
	catch (...)
	{
		setError(errorBuffer, errorBufferSize, "installation failed");
		return 1;
	}
}
