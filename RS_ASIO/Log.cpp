#include "stdafx.h"

#include "Configurator.h"

static bool debugEnabled=false, enabled=false;
static std::filebuf logFileBuffer;
static TimeStamp initTimeStamp;

namespace rslog
{
	std::ostream info(&logFileBuffer);
	std::ostream error(&logFileBuffer);
	bool Enabled() { return enabled; }
	bool DebugEnabled() { return debugEnabled; }

	static std::recursive_mutex logMutex;
	Line::Line(std::ostream& stream, const char* level) : m_lock(logMutex), m_stream(stream)
	{
		if (!stream) return;
		char tmp[24];
		snprintf(tmp, sizeof(tmp), "%0.3lf", (TimeStamp() - initTimeStamp).GetSeconds());
		stream << std::dec << tmp << level;
	}
	Line info_ts() { return Line(info, " [INFO]  "); }
	Line error_ts() { return Line(error, " [ERROR]  "); }

	void InitLog()
	{
		const auto file = GetConfigFilePath();
		if (!GetPrivateProfileIntW(L"Config", L"EnableLogging", 1, file.c_str()))
		{
			info.setstate(std::ios::badbit);
			error.setstate(std::ios::badbit);
			return;
		}
		enabled = logFileBuffer.open("RS_ASIO-log.txt", std::ios_base::out | std::ios_base::trunc)!=nullptr;
        debugEnabled=enabled &&
			GetPrivateProfileIntW(L"Config", L"EnableDebug", 0, file.c_str()) != 0;
		initTimeStamp = TimeStamp();

	}

	void CleanupLog()
	{
		enabled=debugEnabled=false;
		if (logFileBuffer.is_open()) logFileBuffer.close();
	}
}