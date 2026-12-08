// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <holonight_images/svg.h>

class QSvgRenderer;

namespace HolonightImages {
SvgInspection prepareSvg(QSvgRenderer& renderer, const QByteArray& bytes, const std::atomic_bool& cancelled,
                         SvgAnimation animation);
SvgRenderResult renderPreparedSvg(QSvgRenderer& renderer, const SvgInspection& inspection,
                                  const SvgRenderOptions& options, const std::atomic_bool& cancelled);
}  // namespace HolonightImages
