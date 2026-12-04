/*
 * Copyright (c) 2026-present, the Oxide contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>

class QIcon;

// Oxide, the stable app of this fork (Fork/stable/README.md), starts the browser from its launcher, Oxide.exe, which
// says where the stable app keeps its files through OXIDE_STABLE_DIR. The launcher installs newer builds beside the
// running one and writes what it knows to status.json; this side shows it, and hands "Restart to update" and "Roll
// back" to the launcher through the exit status. A browser started without the launcher does none of this.
namespace Ladybird::StableChannel {

// Called first in main(). Returns an exit status when this process should end at once: a packaged copy that was
// started directly starts its launcher instead.
Optional<int> early_init();

// Called once the browser has its first window: shows update notices, and adds the stable app's items to Help.
void start();

// Once a restart was asked for and the browser has quit: the exit status that has the launcher start the browser
// again. Empty when no launcher started this browser, which then restarts itself as usual.
Optional<int> exit_status_for_restart();

// The stable app's window icon, when its launcher started this browser.
QIcon const* window_icon(bool is_private);

}
