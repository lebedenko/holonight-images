// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QTransform>

#include <holonight_images/isolated.h>

namespace HolonightImages::Experiment {
extern thread_local int workerLaunches;
extern thread_local void (*workerReady)(const QString&, const QString&);
IsolatedResult<SvgRenderResult> renderViewport(const QString& runtime, QIODevice& source, QSize viewport,
                                               const QTransform& documentToDevice, const std::atomic_bool& cancelled);
}  // namespace HolonightImages::Experiment
