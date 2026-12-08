// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonArray>
#include <QJsonObject>

#include <holonight_images/svg.h>

namespace Comparison {
inline constexpr qint64 quickLookSvgInputBytes = 10LL * 1024 * 1024;
inline constexpr qint64 quickLookSvgOutputBytes = 256LL * 1024 * 1024;

inline QJsonObject svgReply(const HolonightImages::SvgInspection& inspection) {
  const auto& facts = inspection.facts;
  return {{"outcome", int(inspection.outcome)},
          {"resource_reason", int(inspection.resourceReason)},
          {"default_size", QJsonArray{facts.defaultSize.width(), facts.defaultSize.height()}},
          {"view_box", QJsonArray{facts.viewBox.x(), facts.viewBox.y(), facts.viewBox.width(), facts.viewBox.height()}},
          {"document_size", QJsonArray{facts.documentSize.width(), facts.documentSize.height()}}};
}
}  // namespace Comparison
