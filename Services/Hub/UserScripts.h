/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/StringView.h>

namespace Hub {

// The user scripts, which run in every top-level document of a tab, as soon as the document is active.
//
// They are read from the colon-separated paths in LADYBIRD_USER_SCRIPTS, or else from
// $XDG_CONFIG_HOME/ladybird/user.js. A path that does not exist is skipped. Each script runs in a function of its
// own, which `prelude` (which may be empty) precedes. The scripts are read again for each page, so an edit takes
// effect on the next navigation.
//
// Returns an empty string when there is no user script.
String load_user_scripts(StringView prelude);

}
