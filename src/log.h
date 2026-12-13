// Leveled logging for hoi4-shim.
//
// Every diagnostic goes through hoi4_log().  Lines are always written to
// stderr and, unless disabled, appended to a log file.
//
// Env:
//   HOI4_SHIM_LOG_LEVEL=error|warn|info|debug|trace   (default info)
//   HOI4_SHIM_LOG=<path>|0                            (default
//                        ~/Library/Logs/hoi4-shim.log; 0/off disables the file)
//
// The log file rotates at 2 MB, keeping one backup (<path>.1).

#ifndef HOI4_SHIM_LOG_H
#define HOI4_SHIM_LOG_H

typedef enum {
    HOI4_LOG_ERROR = 0,
    HOI4_LOG_WARN,
    HOI4_LOG_INFO,
    HOI4_LOG_DEBUG,
    HOI4_LOG_TRACE
} hoi4_log_level;

// printf-style.  Cheap no-op when the level is filtered out.
void hoi4_log(hoi4_log_level level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#endif // HOI4_SHIM_LOG_H
