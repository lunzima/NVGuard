#ifndef NVGUARD_GUARDS_H
#define NVGUARD_GUARDS_H

#include "config.h"

int ClocksInit(void);
int ClocksQueryRange(ClockRange *range, char *err, size_t errsz);
int ClocksApply(const DaemonConfig *cfg, int *state);
void ClocksShutdown(void);

int PlatformBoostGuard(const DaemonConfig *cfg);
int NvtoppsGuard(const DaemonConfig *cfg);
int NpcfGuard(const DaemonConfig *cfg);

#endif
