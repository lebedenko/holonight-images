// SPDX-License-Identifier: GPL-3.0-or-later
#include <QBuffer>
#include <QColorSpace>
#include <QFile>

#include <cmath>
#include <holonight_images/isolated.h>
#include <stdexcept>

using namespace HolonightImages;
namespace {
void require(bool condition, const QString& message) {
  if (!condition) {
    throw std::runtime_error(message.toStdString());
  }
}

bool near(const QColor& actual, const QColor& expected) {
  constexpr int tolerance = 4;
  return std::abs(actual.red() - expected.red()) <= tolerance &&
         std::abs(actual.green() - expected.green()) <= tolerance &&
         std::abs(actual.blue() - expected.blue()) <= tolerance &&
         std::abs(actual.alpha() - expected.alpha()) <= tolerance;
}
}  // namespace

void checkStillImages(const IsolatedClient& client, const QString& fixtures, const Limits& limits) {
  const std::atomic_bool running{false};
  for (const auto& suffix : {QStringLiteral(".avif"), QStringLiteral(".heic")}) {
    const bool avif = suffix == QStringLiteral(".avif");
    const QByteArray format = avif ? "avif" : "heif";
    const auto bytes = [&](const QString& stem) {
      QFile file(fixtures + '/' + stem + suffix);
      require(file.open(QIODevice::ReadOnly), file.fileName());
      return file.readAll();
    };
    const auto decode = [&](QByteArray data, const DecodeOptions& options) {
      QBuffer input(&data);
      require(input.open(QIODevice::ReadOnly), QStringLiteral("fixture buffer"));
      auto reply = client.decode(input, options, running);
      require(reply.runtime == RuntimeStatus::Success && reply.result.has_value(), reply.diagnostic);
      return std::move(*reply.result);
    };
    const auto check = [&](const QString& stem, QSize size, QSize bound = {}) {
      auto result = decode(bytes(stem), {.limits = limits, .bound = bound});
      require(result.outcome == Outcome::Success && result.inspection.format == format && result.image.size() == size &&
                  result.image.colorSpace() == QColorSpace::SRgb,
              stem + suffix + QStringLiteral(" outcome, label, dimensions or color space"));
      return result.image;
    };

    const auto oriented = check(QStringLiteral("p3"), {48, 64}, {100, 100});
    const auto first = avif ? QColor(0, 131, 0) : QColor(Qt::red);
    const auto last = avif ? QColor(Qt::red) : QColor(0, 131, 0);
    require(near(oriented.pixelColor(8, 8), first) && near(oriented.pixelColor(39, 55), last),
            suffix + QStringLiteral(" rotated and mirrored pixels"));
    check(QStringLiteral("p3"), {18, 24}, {24, 24});
    const auto primary = check(QStringLiteral("primary-second"), {96, 48});
    require(near(primary.pixelColor(48, 24), QColor(Qt::yellow)), suffix + QStringLiteral(" primary item pixels"));
    const auto alpha = check(QStringLiteral("alpha"), {64, 48});
    require(near(alpha.pixelColor(32, 24), QColor(64, 128, 192, 128)), suffix + QStringLiteral(" alpha pixels"));

    const DecodeOptions options{.limits = limits, .bound = {}};
    for (const auto& stem : {QStringLiteral("pq"), QStringLiteral("hlg")}) {
      const auto hdr = decode(bytes(stem), options);
      require(hdr.outcome == Outcome::Unsupported && hdr.image.isNull(), stem + suffix);
    }
    const auto full = bytes(QStringLiteral("p3"));
    for (const auto& damaged : {QByteArray("invalid image"), full.first(full.size() / 2)}) {
      const auto failure = decode(damaged, options);
      require(failure.outcome != Outcome::Success && failure.image.isNull(),
              suffix + QStringLiteral(" malformed or truncated image"));
    }
    auto restricted = options;
    restricted.limits.sourcePixels = 1024;
    const auto overBudget = decode(full, restricted);
    require(overBudget.outcome == Outcome::ResourceLimit && overBudget.image.isNull(),
            suffix + QStringLiteral(" source pixel limit"));
  }
}
