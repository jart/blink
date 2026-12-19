#ifndef BLINK_UTIL_H_
#define BLINK_UTIL_H_
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <wchar.h>
#include "builtin.h"
#include "types.h"

typedef void aborthook_f(void);

extern int optind_;
extern char *optarg_;
extern const short kCp437[256];

_Noreturn void Abort(void);
bool EndsWith(const char *, const char *);
bool StartsWith(const char *, const char *);
char *Commandv(const char *, char *, size_t);
char *FormatInt64(char *, int64_t);
char *FormatInt64Thousands(char *, int64_t);
char *FormatSize(char *, uint64_t, uint64_t);
char *FormatUint64(char *, uint64_t);
char *FormatUint64Thousands(char *, uint64_t);
char *GetStartDir(void);
char *realpath_(const char *, char *);
double fma_(double, double, double);
float fmaf_(float, float, float);
char *strchrnul_(const char *, int);
const char *DescribeHostErrno(int);
const char *DescribeSignal(int);
const char *doublenul(const char *, unsigned);
int GetCpu(int *, int *);
int GetCpuCount(void);
int GetOpt(int, char *const[], const char *);
int vasprintf_(char **, const char *, va_list);
int wcwidth_(wchar_t);
long IsProcessTainted(void);
long Magikarp(u8 *, long);
ssize_t UninterruptibleWrite(int, const void *, size_t);
ssize_t readansi(int, char *, size_t);
u64 Vigna(u64[1]);
u64 tpenc(uint32_t);
void *Deflate(const void *, unsigned, unsigned *);
void *memccpy_(void *, const void *, int, size_t);
void AtAbort(aborthook_f *);
void Inflate(void *, unsigned, const void *, unsigned);
bool TryInflate(void *, unsigned, const void *, unsigned);

#ifndef HAVE_STRCHRNUL
#ifdef strchrnul
#undef strchrnul
#endif
#define strchrnul strchrnul_
#endif

#ifndef HAVE_VASPRINTF
#ifdef vasprintf
#undef vasprintf
#endif
#define vasprintf vasprintf_
#endif

#ifndef HAVE_REALPATH
#ifdef realpath
#undef realpath
#endif
#define realpath realpath_
#endif

#if !defined(HAVE_MEMCCPY) || defined(TINY)
#ifdef memccpy
#undef memccpy
#endif
#define memccpy memccpy_
#endif

#ifndef HAVE_WCWIDTH
#ifdef wcwidth
#undef wcwidth
#endif
#define wcwidth wcwidth_
#endif

#endif /* BLINK_UTIL_H_ */
