#ifndef XBDM_CRT_STRING_H
#define XBDM_CRT_STRING_H
#include "stddef.h"
void *__cdecl memcpy(void *, const void *, size_t);
void *__cdecl memmove(void *, const void *, size_t);
void *__cdecl memset(void *, int, size_t);
int __cdecl memcmp(const void *, const void *, size_t);
void *__cdecl memchr(const void *, int, size_t);
char *__cdecl strcpy(char *, const char *);
char *__cdecl strncpy(char *, const char *, size_t);
char *__cdecl strcat(char *, const char *);
int __cdecl strcmp(const char *, const char *);
int __cdecl strncmp(const char *, const char *, size_t);
size_t __cdecl strlen(const char *);
char *__cdecl strchr(const char *, int);
char *__cdecl strrchr(const char *, int);
char *__cdecl strstr(const char *, const char *);
int __cdecl _stricmp(const char *, const char *);
int __cdecl _strnicmp(const char *, const char *, size_t);
int __cdecl _memicmp(const void *, const void *, size_t);
char *__cdecl _strlwr(char *);
#include "wchar.h"
#endif
