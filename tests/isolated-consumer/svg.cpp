// SPDX-License-Identifier: GPL-3.0-or-later
#include <QBuffer>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstring>
#include <holonight_images/isolated.h>
#include <print>
#include <stdexcept>

using namespace HolonightImages;
namespace {
void require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}
class FailedRead : public QBuffer {
 protected:
  qint64 readData(char* /*data*/, qint64 /*maxSize*/) override { return -1; }
};
void localFailures() {
  IsolatedClient client("/missing-runtime");
  const std::atomic_bool cancelled{false};
  auto check = [&](QIODevice& source, const IsolatedSvgRenderOptions& options, Outcome expected) {
    const auto result = client.rasterizeSvg(source, options, cancelled);
    require(result.runtime == RuntimeStatus::Success && result.result &&
                result.result->inspection.outcome == expected && result.result->image.isNull(),
            "incorrect local rejection");
  };
  const IsolatedSvgRenderOptions options{.bound = {128, 128}};
  QBuffer closed;
  check(closed, options, Outcome::IoFailure);
  FailedRead failed;
  require(failed.open(QIODevice::ReadOnly), "open failing device");
  check(failed, options, Outcome::IoFailure);
  require(failed.isOpen(), "caller device closed");
  check(failed, {.bound = {}}, Outcome::ResourceLimit);
  check(failed, {.bound = {128, 128}, .inputBytes = 0}, Outcome::ResourceLimit);
  check(failed, {.bound = {128, 128}, .outputBytes = 0}, Outcome::ResourceLimit);
  const auto viewportLimit = [&](const IsolatedSvgRenderOptions& options, const QTransform& transform) {
    const auto rejected = client.rasterizeSvgViewport(failed, options, transform, cancelled);
    require(rejected.result && rejected.result->inspection.outcome == Outcome::ResourceLimit &&
                rejected.result->image.isNull(),
            "invalid viewport accepted");
  };
  viewportLimit({.bound = {16385, 1}}, {});
  viewportLimit({.bound = {2, 2}, .outputBytes = 15}, {});
  viewportLimit(options, QTransform::fromScale(1, 0));
  viewportLimit(options, QTransform(1, 0, 1e-15, 0, 1, 0, 0, 0, 1));
}
void checkViewport(const QString& runtime, bool available) {
  const IsolatedClient client(runtime);
  std::atomic_bool cancelled{false};
  QBuffer source;
  source.setData("<svg width='1' height='1'><rect width='1' height='1' fill='red'/></svg>");
  require(source.open(QIODevice::ReadOnly), "open viewport source");
  const IsolatedSvgRenderOptions options{.bound = {2, 2}, .outputBytes = 16};
  const auto transform = QTransform::fromTranslate(1, 0);
  const auto reply = client.rasterizeSvgViewport(source, options, transform, cancelled);
  if (!available) {
    require(reply.runtime == RuntimeStatus::Unavailable && !reply.result &&
                reply.diagnostic.contains("runtime lacks SVG viewport support"),
            qPrintable(reply.diagnostic));
    return;
  }
  require(reply.runtime == RuntimeStatus::Success && reply.result, qPrintable(reply.diagnostic));
  const auto& pixels = reply.result->image;
  require(pixels.size() == QSize(2, 2) && pixels.format() == QImage::Format_RGBA8888_Premultiplied &&
              pixels.pixelColor(0, 0) == QColor(Qt::transparent) && pixels.pixelColor(1, 0) == QColor(Qt::red),
          "incorrect viewport pixels");
  cancelled.store(true);
  const auto stopped = client.rasterizeSvgViewport(source, options, transform, cancelled);
  require(stopped.runtime == RuntimeStatus::Cancelled && !stopped.result, "cancelled viewport returned pixels");
  require(source.isOpen(), "caller device closed");
}
void checkTransaction(const QString& runtime) {
  QBuffer source;
  source.setData("<svg width='7.5' height='3.5'><rect width='8' height='4' fill='red'/></svg>");
  require(source.open(QIODevice::ReadOnly) && source.seek(1), "SVG source seek");
  std::atomic_bool cancelled{false};
  const IsolatedClient client(runtime);
  const auto inspect = [](const SvgInspection& inspection) {
    require(inspection.facts.documentSize == QSizeF(7.5, 3.5), "unexpected SVG geometry");
  };
  const auto hit = client.svgSourceTransaction(source, 1024, 1, cancelled, [&](const SvgInspection& inspection) {
    inspect(inspection);
    return std::nullopt;
  });
  require(hit.result && hit.result->inspection.outcome == Outcome::Success && hit.result->image.isNull(),
          qPrintable(hit.diagnostic));
  const auto miss = client.svgSourceTransaction(source, 1024, 65536, cancelled, [&](const SvgInspection& inspection) {
    inspect(inspection);
    return QSize(128, 128);
  });
  require(miss.result && miss.result->image.size() == QSize(128, 60), qPrintable(miss.diagnostic));
  QFile manifest(runtime + "/manifest.json");
  require(manifest.open(QIODevice::ReadOnly), "open runtime manifest");
  const bool capable = QJsonDocument::fromJson(manifest.readAll()).object().contains("svgCachedPng");
  for (const bool render : {false, true}) {
    const auto cached = client.svgSourceTransaction(
        source, 1024, 65536, cancelled,
        [&](const SvgInspection& inspection, const SvgCacheDecoder& decode) -> std::optional<QSize> {
          inspect(inspection);
          require(static_cast<bool>(decode) == capable, "unexpected SVG cache capability");
          if (decode) {
            QBuffer candidate;
            candidate.setData("damaged");
            require(candidate.open(QIODevice::ReadOnly), "open candidate");
            const DecodeOptions bounded{
                .limits =
                    {
                        .inputBytes = 65536,
                        .sourcePixels = 600,
                        .sourceExtent = 30,
                        .decodedBytes = 65536,
                        .metadataBytes = 1024,
                        .tiffMetadataBytes = 1024,
                        .metadataRecords = 64,
                    },
                .bound = {30, 20},
            };
            require(decode(candidate, bounded).outcome != Outcome::Success, "damaged cache candidate accepted");
            QImage blue(30, 20, QImage::Format_ARGB32);
            blue.fill(Qt::blue);
            QByteArray bytes;
            QBuffer encoder(&bytes);
            require(encoder.open(QIODevice::WriteOnly) && blue.save(&encoder, "PNG"), "encode PNG");
            candidate.close();
            candidate.setData(bytes);
            require(candidate.open(QIODevice::ReadOnly), "open PNG candidate");
            const auto decoded = decode(candidate, bounded);
            require(decoded.outcome == Outcome::Success && decoded.image.pixelColor(0, 0) == QColor(Qt::blue),
                    "unexpected cache pixels");
          }
          return render ? std::optional{QSize(128, 128)} : std::nullopt;
        });
    require(cached.runtime == RuntimeStatus::Success && cached.result &&
                (render ? cached.result->image.size() == QSize(128, 60) : cached.result->image.isNull()),
            qPrintable(cached.diagnostic));
  }
  const auto stopped =
      client.svgSourceTransaction(source, 1024, 65536, cancelled, [&](const SvgInspection& inspection) {
        inspect(inspection);
        cancelled.store(true);
        return QSize(128, 128);
      });
  require(stopped.runtime == RuntimeStatus::Cancelled && !stopped.result, qPrintable(stopped.diagnostic));
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    if (argc == 2 && QCoreApplication::arguments()[1] == "--local-failures") {
      localFailures();
      return 0;
    }
    if (argc == 3 && QCoreApplication::arguments()[2].startsWith("--viewport")) {
      checkViewport(QCoreApplication::arguments()[1], QCoreApplication::arguments()[2] == "--viewport");
      return 0;
    }
    if (argc == 3 && QCoreApplication::arguments()[2] == "--transaction") {
      checkTransaction(QCoreApplication::arguments()[1]);
      return 0;
    }
    const auto args = QCoreApplication::arguments();
    const bool transaction = argc == 8 && args[7] == "--source-transaction";
    require(argc == 7 || transaction, "runtime, fixture, bound, input budget, output budget, and output file required");
    QFile file(args[2]);
    require(file.open(QIODevice::ReadOnly), "fixture open failed");
    const auto size = args[3].toInt();
    const IsolatedSvgRenderOptions options{
        .bound = {size, size},
        .inputBytes = args[4].toLongLong(),
        .outputBytes = args[5].toLongLong(),
    };
    const std::atomic_bool cancelled{false};
    require(file.seek(1), "fixture seek failed");
    const IsolatedClient client(args[1]);
    const auto isolated = transaction
                              ? client.svgSourceTransaction(file, options.inputBytes, options.outputBytes, cancelled,
                                                            [&](const SvgInspection&) { return options.bound; })
                              : client.rasterizeSvg(file, options, cancelled);
    require(file.isOpen(), "caller device closed");
    QJsonObject record{{"runtime", static_cast<int>(isolated.runtime)}, {"diagnostic", isolated.diagnostic}};
    if (isolated.result) {
      const auto source = loadSvg(file, options.inputBytes, cancelled);
      SvgRenderResult direct;
      if (source.outcome == Outcome::Success) {
        direct = rasterizeSvg(source.bytes, {.bound = options.bound, .outputBytes = options.outputBytes}, cancelled);
      } else {
        direct.inspection.outcome = source.outcome;
      }
      const auto& actual = *isolated.result;
      const auto& facts = actual.inspection.facts;
      require(actual.inspection.outcome == direct.inspection.outcome &&
                  actual.inspection.resourceReason == direct.inspection.resourceReason &&
                  facts.defaultSize == direct.inspection.facts.defaultSize &&
                  facts.viewBox == direct.inspection.facts.viewBox &&
                  facts.documentSize == direct.inspection.facts.documentSize,
              "provider outcome or geometry mismatch");
      const auto& image = actual.image;
      require(image == direct.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied), "provider pixel mismatch");
      record["outcome"] = static_cast<int>(actual.inspection.outcome);
      record["resource_reason"] = static_cast<int>(actual.inspection.resourceReason);
      record["default_size"] = QJsonArray{facts.defaultSize.width(), facts.defaultSize.height()};
      record["view_box"] =
          QJsonArray{facts.viewBox.x(), facts.viewBox.y(), facts.viewBox.width(), facts.viewBox.height()};
      record["document_size"] = QJsonArray{facts.documentSize.width(), facts.documentSize.height()};
      record["width"] = image.width();
      record["height"] = image.height();
      if (!image.isNull()) {
        require(image.format() == QImage::Format_RGBA8888_Premultiplied, "wrong pixel format");
        QFile output(args[6]);
        QByteArray pixels(image.sizeInBytes(), Qt::Uninitialized);
        std::memcpy(pixels.data(), image.constBits(), static_cast<size_t>(pixels.size()));
        require(output.open(QIODevice::WriteOnly) && output.write(pixels) == pixels.size(),
                "pixel evidence write failed");
      }
    }
    std::println("{}", QJsonDocument(record).toJson(QJsonDocument::Compact).constData());
    return 0;
  } catch (const std::exception& error) {
    std::println(stderr, "{}", error.what());
    return 1;
  }
}
