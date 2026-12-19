#include "stdafx.h"

#include "Configurator.h"

static bool debugEnabled = false;
static std::filebuf logFileBuffer;
static TimeStamp initTimeStamp;

namespace rslog
{
	std::ostream info(&logFileBuffer);
	std::ostream error(&logFileBuffer);
	bool DebugEnabled() { return debugEnabled; }

	std::ostream& info_ts()
	{
		if (!info) return info;
		char tmp[16];
		snprintf(tmp, sizeof(tmp), "%0.3lf", (TimeStamp() - initTimeStamp).GetSeconds());

		return info << tmp << " [INFO]  ";
	}

	std::ostream& error_ts()
	{
		if (!error) return error;
		char tmp[16];
		snprintf(tmp, sizeof(tmp), "%0.3lf", (TimeStamp() - initTimeStamp).GetSeconds());

		return error << tmp << " [ERROR]  ";
	}

	void InitLog()
	{
		const auto file = GetConfigFilePath();
		if (!GetPrivateProfileIntW(L"Config", L"EnableLogging", 1, file.c_str()))
		{
			info.setstate(std::ios::badbit);
			error.setstate(std::ios::badbit);
			return;
		}
		debugEnabled = GetPrivateProfileIntW(L"Config", L"EnableDebug", 0, file.c_str()) != 0;
		logFileBuffer.open("RS_ASIO-log.txt", std::ios_base::out | std::ios_base::trunc);
		initTimeStamp = TimeStamp();

	}

	void CleanupLog()
	{
		if (logFileBuffer.is_open()) logFileBuffer.close();
	}
}