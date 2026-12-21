// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QSet>
#include <QStringList>
namespace HolonightImages {
inline bool validLinkedNames(const QStringList& names) {
  if (names.size() > 256) return false;
  QSet<QString> unique(names.begin(), names.end());
  if (unique.size() != names.size()) return false;
  for (const auto& name : names) {
    if (name.isEmpty() || name.trimmed() != name || !name.isValidUtf16() || name.toUtf8().size() > 1024) return false;
    for (auto c : name)
      if (c.category() == QChar::Other_Control || QStringLiteral("%\\?#:").contains(c)) return false;
    for (const auto& part : name.split('/'))
      if (part.isEmpty() || part == "." || part == "..") return false;
    for (auto pos = name.indexOf('/'); pos >= 0; pos = name.indexOf('/', pos + 1))
      if (unique.contains(name.left(pos))) return false;
  }
  return true;
}
}  // namespace HolonightImages
