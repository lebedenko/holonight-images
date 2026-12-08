// SPDX-License-Identifier: GPL-3.0-or-later
#include "quick-look-svg.h"

#include <QCoreApplication>
#include <QFile>
#include <QImageReader>
#include <QJsonDocument>

#include <cstdio>

int main(int argc, char** argv) {
  const QCoreApplication app(argc, argv);
  if (argc != 4) return 1;
  QImageReader::setAllocationLimit(256);
  QFile file(QString::fromLocal8Bit(argv[1]));
  if (!file.open(QIODevice::ReadOnly)) return 1;
  using namespace HolonightImages;
  const std::atomic_bool cancelled{false};
  const auto source = loadSvg(file, Comparison::quickLookSvgInputBytes, cancelled);
  SvgInspection inspection{.outcome = source.outcome, .facts = {}};
  QImage pixels;
  if (source.outcome == Outcome::Success) {
    inspection = inspectSvg(source.bytes, cancelled);
    if (inspection.outcome == Outcome::Success) {
      const QSize requested(QString::fromLocal8Bit(argv[2]).toInt(), QString::fromLocal8Bit(argv[3]).toInt());
      const auto rendered = rasterizeSvg(
          source.bytes, {.bound = requested, .outputBytes = Comparison::quickLookSvgOutputBytes}, cancelled);
      inspection.outcome = rendered.inspection.outcome;
      inspection.resourceReason = rendered.inspection.resourceReason;
      pixels = rendered.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
      if (inspection.outcome == Outcome::Success && pixels.isNull()) return 1;
    }
  }
  auto reply = Comparison::svgReply(inspection);
  reply["width"] = pixels.width();
  reply["height"] = pixels.height();
  const auto json = QJsonDocument(reply).toJson(QJsonDocument::Compact);
  if (std::fprintf(stdout, "%s\n", json.constData()) < 0) return 1;
  if (!pixels.isNull() &&
      std::fwrite(pixels.constBits(), 1, size_t(pixels.sizeInBytes()), stdout) != size_t(pixels.sizeInBytes()))
    return 1;
  return std::fflush(stdout) == 0 ? 0 : 1;
}
