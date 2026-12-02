#include <psyz.h>
#include <psyz/log.h>
#include <stdarg.h>
#include <stdio.h>

void psyz_log(unsigned int level, const char* file, unsigned int line,
              const char* func, const char* fmt, ...) {
    static const char levels[] = "DIWE";
    va_list args;

    // Only emit warnings and errors to stderr by default to avoid flooding the
    // 3DS bottom-screen console.
    if (level < 2 || level >= sizeof(levels) - 1) {
        return;
    }

    va_start(args, fmt);
    fprintf(stderr, "[%c][%s:%d][%s] ", levels[level], file, (int)line, func);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}
