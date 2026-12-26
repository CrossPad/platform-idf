// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

/** Where the install fw_install_status() tells about is. */
enum class FwInstallPhase : uint8_t { Idle, Verifying, Writing, Done, Failed };
