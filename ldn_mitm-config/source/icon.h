#pragma once

#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

void iconLoad(const char *nro_path, int size);
bool iconIsLoaded(void);
void iconDraw(PrintConsole *console, int x, int y);

#ifdef __cplusplus
}
#endif
