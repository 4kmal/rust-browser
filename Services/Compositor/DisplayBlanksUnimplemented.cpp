/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/DisplayBlanks.h>

namespace Compositor {

OwnPtr<DisplayBlanks> watch_blanks_of_display(u64, TicksOfDisplay)
{
    return nullptr;
}

}
