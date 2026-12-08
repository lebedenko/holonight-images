// SPDX-License-Identifier: GPL-3.0-or-later
#include <QBuffer>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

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
  qint64 readData(char*, qint64) override { return -1; }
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
}
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  try {
    if (argc == 2 && app.arguments()[1] == "--local-failures") {
      localFailures();
      return 0;
    }
    if (argc == 3 && app.arguments()[2] == "--transaction") {
      QBuffer source;
      source.setData("<svg width='7.5' height='3.5'><rect width='8' height='4' fill='red'/></svg>");
      require(source.open(QIODevice::ReadOnly) && source.seek(1), "SVG source seek");
      std::atomic_bool cancelled{false};
      const IsolatedClient client(app.arguments()[1]);
      const auto inspect = [](const SvgInspection& inspection) {
        require(inspection.facts.documentSize == QSizeF(7.5, 3.5), "unexpected SVG geometry");
      };
      const auto hit = client.svgSourceTransaction(source, 1024, 1, cancelled, [&](const SvgInspection& inspection) {
        inspect(inspection);
        return std::nullopt;
      });
      require(hit.result && hit.result->inspection.outcome == Outcome::Success && hit.result->image.isNull(),
              qPrintable(hit.diagnostic));
      const auto miss =
          client.svgSourceTransaction(source, 1024, 65536, cancelled, [&](const SvgInspection& inspection) {
            inspect(inspection);
            return QSize(128, 128);
          });
      require(miss.result && miss.result->image.size() == QSize(128, 60), qPrintable(miss.diagnostic));
      QFile manifest(app.arguments()[1] + "/manifest.json");
      require(manifest.open(QIODevice::ReadOnly), "open runtime manifest");
      const bool capable = QJsonDocument::fromJson(manifest.readAll()).object().contains("svgCachedPng");
      for (const bool render : {false, true}) {
        const auto cached = client.svgSourceTransaction(
            source, 1024, 65536, cancelled,
            [&](const SvgInspection& inspection, const SvgCacheDecoder& decode) -> std::optional<QSize> {
              inspect(inspection);
              require(bool(decode) == capable, "unexpected SVG cache capability");
              if (decode) {
                QBuffer candidate;
                candidate.setData("damaged");
                require(candidate.open(QIODevice::ReadOnly), "open candidate");
                const DecodeOptions bounded{.limits = {.inputBytes = 65536,
                                                       .sourcePixels = 600,
                                                       .sourceExtent = 30,
                                                       .decodedBytes = 65536,
                                                       .metadataBytes = 1024,
                                                       .tiffMetadataBytes = 1024,
                                                       .metadataRecords = 64},
                                            .bound = {30, 20}};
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
      return 0;
    }
    const auto args = app.arguments();
    const bool transaction = argc == 8 && args[7] == "--source-transaction";
    require(argc == 7 || transaction, "runtime, fixture, bound, input budget, output budget, and output file required");
    QFile file(args[2]);
    require(file.open(QIODevice::ReadOnly), "fixture open failed");
    const auto size = args[3].toInt();
    const IsolatedSvgRenderOptions options{
        .bound = {size, size}, .inputBytes = args[4].toLongLong(), .outputBytes = args[5].toLongLong()};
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
        require(output.open(QIODevice::WriteOnly) && output.write(reinterpret_cast<const char*>(image.constBits()),
                                                                  image.sizeInBytes()) == image.sizeInBytes(),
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
