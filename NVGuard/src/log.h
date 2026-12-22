#ifndef NVGUARD_LOG_H
#define NVGUARD_LOG_H

void LogOpen(void);
void LogClose(void);
void LogSetConsole(int enabled);
void LogSetFileEnabled(int enabled);
void Logf(const char *fmt, ...);

#endif
