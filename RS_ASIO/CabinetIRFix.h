#pragma once

#include <cstdint>

// The cabinet effect rejects impulse responses authored at a different rate.
// Resample its already-fetched media in place at load time, before that check.
// Return false so the rate transaction can restore 48 kHz on failure.
bool InstallCabinetIRProbe(uintptr_t siteRva);
