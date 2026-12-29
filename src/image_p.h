// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <holonight_images/image.h>

namespace HolonightImages {
// Private seam for codecs that return a larger image than the requested bound.
void finalizeRaster(DecodeResult& result, const DecodeOptions& options, const std::atomic_bool& cancelled,
                    QImage (*resize)(const QImage&, QSize));
}  // namespace HolonightImages
