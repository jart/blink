#ifndef BLINK_SIGNAL_H_
#define BLINK_SIGNAL_H_
#include "blink/linux.h"
#include "blink/machine.h"

// stack frame pushed by DeliverSignalToUser(). the restorer address is
// popped by the handler's ret, so __restore_rt runs with rsp at &si.
struct SignalFrame {
  u8 ret[8];
  struct siginfo_linux si;
  struct ucontext_linux uc;
  struct fpstate_linux fp;
  // linux xsave extended state, which follows the legacy fxsave area
  u8 xsave_header[64];
  u8 ymmh[16][16];
  u8 magic2[16];
};

bool IsSignalSerious(int);
bool IsSignalQueueable(int);
void SigRestore(struct Machine *);
bool IsSignalIgnoredByDefault(int);
bool IsSignalDefaultEmulated(int);
void SetHostSignalDefault(int);
void OnSignal(int, siginfo_t *, void *);
void EnqueueSignal(struct Machine *, int);
void DeliverSignal(struct Machine *, int, int);
void TerminateSignal(struct Machine *, int, int);
int ConsumeSignal(struct Machine *, int *, bool *);
void DeliverSignalToUser(struct Machine *, int, int);

#endif /* BLINK_SIGNAL_H_ */
