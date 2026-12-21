// SPDX-License-Identifier: GPL-3.0-or-later
#include "linked-acquisition.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QPainter>
#include <QSvgRenderer>
#include <QTemporaryDir>

#include <fcntl.h>
#include <holonight_images/isolated.h>
#include <print>
#include <unistd.h>

using namespace HolonightImages;
using namespace Comparison;
namespace {
void check(bool ok, const char* what) {
  if (!ok) qFatal("%s", what);
}
void save(const QString& path, const QByteArray& bytes) {
  QFile f(path);
  check(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size(), "fixture write");
}
template <class T>
const T& value(const IsolatedResult<T>& reply) {
  if (!reply.result || reply.runtime != RuntimeStatus::Success)
    qFatal("runtime %d: %s", int(reply.runtime), qPrintable(reply.diagnostic));
  return *reply.result;
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  check(argc >= 2, "expected runtime");
  IsolatedClient client{QString::fromLocal8Bit(argv[1])};
  QTemporaryDir dir;
  check(dir.isValid() && QDir(dir.path()).mkdir("assets"), "fixture directory");
  const auto path = dir.filePath("main.svg");
  const auto asset = dir.filePath("assets/referenced.png");
  QByteArray doc =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="8.5" height="4.25" viewBox="0 0 8 4">
 <image width="3" height="4" href="assets/referenced.png"/>
 <image x="4" width="3" height="4" xlink:href="assets/referenced.png"/></svg>)";
  QImage tile(3, 4, QImage::Format_ARGB32);
  tile.fill(Qt::red);
  tile.setPixelColor(1, 1, QColor(0, 255, 0, 128));
  QByteArray png;
  QBuffer encoded(&png);
  check(encoded.open(QIODevice::WriteOnly) && tile.save(&encoded, "PNG"), "encode fixture");
  save(asset, png);
  save(path, doc);
  int base = open(dir.path().toUtf8(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
  int mainFd = open(path.toUtf8(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  LinkedAcquisition acquisition(base, mainFd, "main.svg");
  close(base);
  close(mainFd);
  std::atomic_bool cancelled{false};
  QElapsedTimer timer;
  timer.start();
  auto main = acquisition.captureMain(cancelled);
  if (argc == 3 && QByteArray(argv[2]) == "--enosys") return main.outcome == CaptureOutcome::IoFailure ? 0 : 1;
  check(main.outcome == CaptureOutcome::Success, "main capture");
  QBuffer source(&main.bytes);
  check(source.open(QIODevice::ReadOnly), "main buffer");
  auto captureNs = timer.nsecsElapsed();
  auto discovery = client.discoverSvgResources(source, cancelled);
  if (argc == 3 && QByteArray(argv[2]) == "--unavailable")
    return discovery.runtime == RuntimeStatus::Unavailable && !discovery.result ? 0 : 1;
  auto names = value(discovery).names;
  check(discovery.result->outcome == Outcome::Success && names == QStringList{"assets/referenced.png"}, "discovery");
  auto start = timer.nsecsElapsed();
  check(acquisition.complete(names, cancelled) == CaptureOutcome::Success, "resource capture");
  auto resources = acquisition.files();
  resources.remove("main.svg");
  captureNs += timer.nsecsElapsed() - start;
  auto acquired = timer.nsecsElapsed();
  check(QFile::remove(asset), "delete resource");
  save(path, "replacement");
  std::println("capture_ns={} discovery_ms={} discovery_peak={}", captureNs, discovery.elapsedMilliseconds,
               discovery.peakMemoryBytes);
  // Independent test oracle, never loaded from a path.
  QSvgRenderer reference;
  reference.setOptions(QtSvg::DisableAnimations);
  check(reference.load(doc.replace("assets/referenced.png", "data:image/png;base64," + png.toBase64())), "reference");
  auto compare = [&](QSize size, const QTransform* transform) {
    auto reply = transform
                     ? client.rasterizeLinkedSvgViewport(source, resources, {.bound = size}, *transform, cancelled)
                     : client.rasterizeLinkedSvg(source, resources, {.bound = size}, cancelled);
    auto& rendered = value(reply);
    check(
        rendered.inspection.outcome == Outcome::Success && rendered.inspection.facts.documentSize == QSizeF(8.5, 4.25),
        "linked render");
    QImage expected(size, QImage::Format_ARGB32_Premultiplied);
    expected.fill(Qt::transparent);
    QPainter painter(&expected);
    if (transform) {
      painter.setRenderHint(QPainter::SmoothPixmapTransform, std::hypot(transform->m11(), transform->m12()) < 1);
      painter.setWorldTransform(*transform);
    }
    reference.render(&painter, QRectF(QPointF{}, transform ? QSizeF(8.5, 4.25) : QSizeF(size)));
    painter.end();
    check(rendered.image.convertToFormat(QImage::Format_RGBA8888) == expected.convertToFormat(QImage::Format_RGBA8888),
          "pixel mismatch");
    if (!transform)
      check(expected.pixelColor(1, 1) == Qt::red && expected.pixelColor(size.width() - 1, 1) == Qt::transparent,
            "independent pixels");
    std::println("width={} render_ms={} worker_ms={} peak={} total_ms={}", size.width(), reply.elapsedMilliseconds,
                 reply.operationMilliseconds, reply.peakMemoryBytes, acquired / 1000000 + reply.elapsedMilliseconds);
  };
  compare({32, 16}, nullptr);
  compare({2048, 1024}, nullptr);
  compare({32, 16}, nullptr);
  for (const auto& transform :
       {QTransform(0, 3, -3, 0, 18, -2), QTransform(4, 0, 0, 4, -3, 1), QTransform::fromScale(0.75, 0.75)})
    compare({19, 23}, &transform);
  check(value(client.rasterizeSvg(source, {.bound = {32, 16}}, cancelled)).inspection.resourceReason ==
            SvgResourceReason::LocalImageReference,
        "ordinary policy");
  cancelled = true;
  check(client.discoverSvgResources(source, cancelled).runtime == RuntimeStatus::Cancelled, "cancel");
}
