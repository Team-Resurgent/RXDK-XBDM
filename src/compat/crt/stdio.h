#ifndef XBDM_CRT_STDIO_H
#define XBDM_CRT_STDIO_H
#include "stddef.h"
#include "stdarg.h"
int __cdecl sprintf(char *, const char *, ...);
int __cdecl _snprintf(char *, size_t, const char *, ...);
int __cdecl _vsnprintf(char *, size_t, const char *, va_list);
int __cdecl vsprintf(char *, const char *, va_list);
int __cdecl sscanf(const char *, const char *, ...);
#endif
