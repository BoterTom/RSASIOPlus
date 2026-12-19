#pragma once

// Avoid evaluating diagnostic arguments on the audio thread when disabled.
#define RS_DEBUG_LOG if (!rslog::DebugEnabled()) {} else rslog::info_ts()

namespace rslog
{
	extern std::ostream info;
	extern std::ostream error;

	std::ostream& info_ts();
	std::ostream& error_ts();

	bool DebugEnabled();
	void InitLog();
	void CleanupLog();
}