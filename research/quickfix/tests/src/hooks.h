#pragma once

#include <cstddef>
#include <string>
#include <vector>

struct BindStats {
  int rewrites = 0;
  int refused = 0;
  int passed = 0;
  std::vector<std::string> requested;
};

BindStats GetBindStats();
void ResetBindStats();

void ArmCloseDelayOnThisThread(unsigned long delay_ms);
void DisarmCloseDelay();
int CloseOnClosedHandleErrors();

bool ThreadStartDelaySupported();
void ArmNextThreadStartDelay(unsigned long delay_ms);

void StartSocketTracking();
size_t TrackedOpenSockets();
