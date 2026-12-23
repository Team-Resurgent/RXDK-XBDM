/* Compatibility shims for building the 4400-era xbdm source with clang (MSVC triple). */
#ifndef _DMCOMPAT_H
#define _DMCOMPAT_H
#ifndef try
#define try __try
#define except __except
#define finally __finally
#endif
#endif
