#pragma once
#include <mutex>
#include <ostream>

// Avoid evaluating diagnostic arguments on the audio thread when disabled.
#define RS_INFO if (!rslog::Enabled()) {} else rslog::info_ts()
#define RS_ERROR if (!rslog::Enabled()) {} else rslog::error_ts()
#define RS_DEBUG_LOG if (!rslog::DebugEnabled()) {} else rslog::info_ts()

namespace rslog
{
	// Retain the lock through the entire stream expression.
	class Line
	{
	public:
		Line(std::ostream& stream, const char* level);
		template<class T> std::ostream& operator<<(const T& value) { return m_stream << value; }
		std::ostream& operator<<(std::ostream& (*fn)(std::ostream&)) { return fn(m_stream); }
	private:
		std::unique_lock<std::recursive_mutex> m_lock;
		std::ostream& m_stream;
	};
	Line info_ts();
	Line error_ts();

	bool DebugEnabled();
	bool Enabled();
	void InitLog();
	void CleanupLog();
}