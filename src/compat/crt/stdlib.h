#ifndef XBDM_CRT_STDLIB_H
#define XBDM_CRT_STDLIB_H
#include "stddef.h"
int __cdecl atoi(const char *);
long __cdecl atol(const char *);
long __cdecl strtol(const char *, char **, int);
unsigned long __cdecl strtoul(const char *, char **, int);
void __cdecl qsort(void *, size_t, size_t, int(__cdecl *)(const void *, const void *));
#endif
