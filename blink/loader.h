#ifndef BLINK_LOADER_H_
#define BLINK_LOADER_H_
#include "elf.h"
#include "machine.h"

bool CanEmulateExecutable(struct Machine *, char **, char ***);
void BootProgram(struct Machine *, struct Elf *, u8);
void LoadProgram(struct Machine *, char *, char *, char **, char **,
                 const char *);
int GetElfHeader(char[64], const char *, const char *);
void LoadDebugSymbols(struct System *);
void LoadFileSymbols(struct System *, const char *, i64);
bool IsSupportedExecutable(const char *, void *, size_t);

#endif /* BLINK_LOADER_H_ */
