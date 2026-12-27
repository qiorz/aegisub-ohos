// Aegisub on OHOS -- logging shim declarations.
//
// libaegisub's LOG_* macros route through whatever log sink is registered.  The
// OHOS port installs a sink that writes to hilog (see log_ohos.cpp), and the
// wx compatibility layer uses the same two helpers so that diagnostics from the
// format handlers land in DevEco's log window too.

#ifndef AGI_OHOS_LOG_H
#define AGI_OHOS_LOG_H

/// Install the hilog-backed log sink.  Idempotent; called on module load.
void agi_ohos_install_log_sink();

/// Route a formatted message to the log sink at warning level.
void agi_ohos_log_warning(const char *msg);
/// Route a formatted message to the log sink at error level.
void agi_ohos_log_error(const char *msg);

#endif // AGI_OHOS_LOG_H
