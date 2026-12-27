// Aegisub on OHOS -- replacement for <libaegisub/log.h>.
//
// Upstream libaegisub's logging layer is a message ring buffer fed through an
// asynchronous `dispatch::Queue` (boost::asio + a worker thread), because the
// desktop application ships a log window and a JSON log emitter.  Neither the
// window nor the JSON emitter exists on OHOS: logs go to hilog and are read in
// DevEco Studio.
//
// Keeping the upstream sink would drag a thread pool and a dispatch queue into
// a phone process for no benefit, so the OHOS core uses a synchronous sink of
// the same shape.  The LOG_* macro spellings are preserved exactly, which is
// what the ~30 upstream call sites depend on.
//
// If the OHOS GUI later grows a log view, it can install its own sink with
// agi::log::SetSink() without touching any LOG_* call site.

#ifndef AGI_OHOS_LIB_LOG_H
#define AGI_OHOS_LIB_LOG_H

#include <libaegisub/fs.h>

#include <cstdint>
#include <ostream>
#include <streambuf>
#include <string>

namespace agi::log {

/// Severity levels (kept in sync with the upstream ordering).
enum Severity {
	Exception, ///< Used when exceptions are thrown
	Assert,    ///< Fatal and non-fatal assert logging
	Warning,   ///< Warnings
	Info,      ///< Information only
	Debug,     ///< Enabled by default when compiled in debug mode.
};

/// Short severity ID, indexed by Severity.
extern const char *Severity_ID;

/// Container to hold a single message.
struct SinkMessage {
	std::string message; ///< Formatted message
	int64_t time;        ///< Time at execution in nanoseconds since epoch
	const char *section; ///< Section info eg "video/open" "video/seek" etc
	const char *file;    ///< Source file
	const char *func;    ///< Function name
	Severity severity;   ///< Severity
	int line;            ///< Source line
};

/// Synchronous sink callback.
using Sink = void (*)(SinkMessage const &sm);

/// Replace the process-wide sink.  Passing nullptr restores the default,
/// which writes to hilog.
void SetSink(Sink sink);

/// Emit a message to the current sink.  Safe to call before any SetSink().
void Emit(SinkMessage const &sm);

/// Generates a message and submits it to the log sink.
///
/// Upstream uses boost::interprocess::obufferstream for the fixed-size message
/// buffer.  Boost.Interprocess is part of the vendored header set, but the log
/// path is on every diagnostic and does not need an interprocess stream buffer
/// at all, so the port uses a plain std::streambuf over the same char buffer.
/// The class shape (and therefore every LOG_* call site) is unchanged.
class Message {
	/// Fixed-capacity stream buffer; upstream's is obufferstream<char, 2048>.
	class BufferStream : public std::streambuf, public std::ostream {
		char buffer[2048];

	public:
		BufferStream() : std::ostream(this) {
			setp(buffer, buffer + sizeof buffer - 1);
		}

		/// Bytes written so far.
		std::streamsize size() const { return pptr() - pbase(); }
		const char *data() const { return pbase(); }
	};

	BufferStream msg;
	SinkMessage sm;

public:
	Message(const char *section, Severity severity, const char *file, const char *func, int line);
	~Message();

	std::ostream &stream() { return msg; }
};

} // namespace agi::log

#define LOG_SINK(section, severity) \
	agi::log::Message(section, severity, __FILE__, __FUNCTION__, __LINE__).stream()
#define LOG_E(section) LOG_SINK(section, agi::log::Exception)
#define LOG_A(section) LOG_SINK(section, agi::log::Assert)
#define LOG_W(section) LOG_SINK(section, agi::log::Warning)
#define LOG_I(section) LOG_SINK(section, agi::log::Info)
#define LOG_D(section) LOG_SINK(section, agi::log::Debug)

#define LOG_W_IF(cond, section) if (cond) LOG_SINK(section, agi::log::Warning)
#define LOG_I_IF(cond, section) if (cond) LOG_SINK(section, agi::log::Info)
#define LOG_D_IF(cond, section) if (cond) LOG_SINK(section, agi::log::Debug)

#endif // AGI_OHOS_LIB_LOG_H
