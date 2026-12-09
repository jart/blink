#ifndef BLINK_DEMANGLER_H_
#define BLINK_DEMANGLER_H_
#include <stddef.h>

int blink_demangle(char *, const char *, size_t);
int blink_is_mangled(const char *);

#endif /* BLINK_DEMANGLER_H_ */
