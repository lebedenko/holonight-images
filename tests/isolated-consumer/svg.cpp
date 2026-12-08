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
    require(argc == 7, "runtime, fixture, bound, input budget, output budget, and output file required");
    const auto args = app.arguments();
    QFile file(args[2]);
    require(file.open(QIODevice::ReadOnly), "fixture open failed");
    const auto size = args[3].toInt();
    const IsolatedSvgRenderOptions options{
        .bound = {size, size}, .inputBytes = args[4].toLongLong(), .outputBytes = args[5].toLongLong()};
    const std::atomic_bool cancelled{false};
    require(file.seek(1), "fixture seek failed");
    const auto isolated = IsolatedClient(args[1]).rasterizeSvg(file, options, cancelled);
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
