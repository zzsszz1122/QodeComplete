// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

namespace QodeComplete::TextProcessor {

// Turns a raw model answer into plain code that can be inserted at the cursor:
// - strips markdown code fences
// - removes echoed <cursor> markers
// - removes code repeated from the end of the prefix
// - removes trailing blank lines
QString clean(const QString &raw, const QString &prefix);

} // namespace QodeComplete::TextProcessor
