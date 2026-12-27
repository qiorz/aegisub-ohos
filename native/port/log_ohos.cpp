// Aegisub on OHOS -- synchronous logging sink backed by hilog.
//
// See native/port/libaegisub/log.h for why the upstream asynchronous sink is
// not used.  This file implements the sink itself and the two helpers that the
// wx compatibility layer needs.

#include <libaegisub/log.h>

#include "log_ohos.h"

#include <hilog/log.h>

#include <chrono>
#include <cstdio>

namespace {
constexpr unsigned int kDomain = 0xA361; // "Aeg1" -- arbitrary but stable
constexpr const char *kTag = "Aegisub";

LogLevel to_hilog(agi::log::Severity sev) {
	switch (sev) {
		case agi::log::Exception:
		case agi::log::Assert:
			return LOG_FATAL;
		case agi::log::Warning:
			return LOG_WARN;
		case agi::log::Info:
			return LOG_INFO;
		case agi::log::Debug:
		default:
			return LOG_DEBUG;
	}
}

/// Default sink: one hilog record per message, tagged with its section.
void hilog_sink(agi::log::SinkMessage const &sm) {
	OH_LOG_Print(LOG_APP, to_hilog(sm.severity), kDomain, kTag,
	             "[%{public}s] %{public}s (%{public}s:%{public}d)",
	             sm.section ? sm.section : "?",
	             sm.message.c_str(),
	             sm.file ? sm.file : "?",
	             sm.line);
}

agi::log::Sink g_sink = nullptr;
} // namespace

namespace agi::log {

const char *Severity_ID = "EAWID";

void SetSink(Sink sink) { g_sink = sink; }

void Emit(SinkMessage const &sm) {
	if (g_sink)
		g_sink(sm);
	else
		hilog_sink(sm);
}

Message::Message(const char *section, Severity severity, const char *file, const char *func, int line)
: msg()
{
	using namespace std::chrono;
	sm.section = section;
	sm.severity = severity;
	sm.file = file;
	sm.func = func;
	sm.line = line;
	sm.time = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

Message::~Message() {
	sm.message.assign(msg.data(), static_cast<size_t>(msg.size()));
	Emit(sm);
}

} // namespace agi::log

// ---------------------------------------------------------------------------
// wx compatibility layer diagnostics
// ---------------------------------------------------------------------------
void agi_ohos_install_log_sink() { agi::log::SetSink(nullptr); }

void agi_ohos_log_warning(const char *msg) {
	if (!msg) return;
	OH_LOG_Print(LOG_APP, LOG_WARN, kDomain, kTag, "%{public}s", msg);
}

void agi_ohos_log_error(const char *msg) {
	if (!msg) return;
	OH_LOG_Print(LOG_APP, LOG_ERROR, kDomain, kTag, "%{public}s", msg);
}
