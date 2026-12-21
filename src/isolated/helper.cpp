// SPDX-License-Identifier: GPL-3.0-or-later
#include "../svg_p.h"
#include "gif-worker.h"
#include "protocol.h"
#include "verification.h"

#include <QBuffer>
#include <QColorSpace>
#include <QCoreApplication>
#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QSvgRenderer>
#include <QtEndian>

#include <cmath>
#include <cstdio>
#include <poll.h>
#include <print>
#include <span>
#include <unistd.h>

using namespace HolonightImages;
using namespace HolonightImages::Isolation;
namespace {
QByteArray readExact(QFile& file, qint64 count) {
  QByteArray bytes;
  while (bytes.size() < count) {
    auto part = file.read(qMin<qint64>(65536, count - bytes.size()));
    if (part.isEmpty()) {
      throw ProtocolError("request EOF");
    }
    bytes += part;
  }
  return bytes;
}
bool transactionCommand(const QJsonObject& record, const Request& request, qint64 count, int sequence,
                        bool sourceDecoded, int& candidates, qint64 retainedSize) {
  integer(record, "transactionVersion", 1, 1);
  integer(record, "sequence", sequence, sequence);
  if (!record["retainedSource"].isBool()) {
    throw ProtocolError("invalid retained source flag");
  }
  const bool retained = record["retainedSource"].toBool();
  if (sequence == 0) {
    if (request.operation != Operation::Inspect || retained) {
      throw ProtocolError("transaction must start with source inspection");
    }
  } else if (request.operation != Operation::Decode || sourceDecoded || (!retained && ++candidates > 4)) {
    throw ProtocolError("invalid transaction command sequence");
  }
  if (retained && (count != 0 || retainedSize > request.options.limits.inputBytes)) {
    throw ProtocolError("unexpected retained source payload");
  }
  return retained;
}
Reply renderViewport(const Request& request, const QByteArray& bytes, const std::atomic_bool& cancelled) {
  Reply reply;
  QSvgRenderer renderer;
  reply.svg.inspection = prepareSvg(renderer, bytes, cancelled, SvgAnimation::Disabled);
  if (reply.svg.inspection.outcome != Outcome::Success) {
    return reply;
  }
  QImage image(request.options.bound, QImage::Format_ARGB32_Premultiplied);
  if (image.isNull()) {
    reply.svg.inspection.outcome = Outcome::ResourceLimit;
    return reply;
  }
  image.fill(Qt::transparent);
  {
    QPainter painter(&image);
    const auto& transform = request.document_to_device;
    painter.setRenderHint(QPainter::SmoothPixmapTransform, std::hypot(transform.m11(), transform.m12()) < 1);
    painter.setWorldTransform(transform);
    renderer.render(&painter, QRectF(QPointF{}, reply.svg.inspection.facts.documentSize));
  }
  reply.svg.image = std::move(image);
  return reply;
}
Reply execute(const Request& request, QByteArray& bytes, bool cachedPng) {
  QBuffer device(&bytes);
  device.open(QIODevice::ReadOnly);
  const std::atomic_bool cancelled{false};
  Reply reply;
  if (isLinked(request.operation)) {
    auto& d = reply.discovery;
    const bool discover = request.operation == Operation::SvgDiscover;
    auto inspection = prepareLinkedSvg(bytes, d.names, discover ? nullptr : &request.resources);
    if (discover) {
      d.outcome = inspection.outcome;
      d.resourceReason = inspection.resourceReason;
      return reply;
    }
    if (inspection.outcome != Outcome::Success) {
      reply.svg.inspection = inspection;
      return reply;
    }
  }
  if (isViewport(request.operation)) {
    return renderViewport(request, bytes, cancelled);
  }
  if (request.operation == Operation::Svg || request.operation == Operation::LinkedSvg) {
    reply.svg = HolonightImages::rasterizeSvg(
        bytes, {.bound = request.options.bound, .outputBytes = request.options.limits.decodedBytes}, cancelled);
    return reply;
  }
  // Sniff and reject formats outside this milestone before invoking the provider.
  const auto format = canonicalFormat(QImageReader::imageFormat(&device));
  const bool stillContainer = format == "avif" || format == "heif";
  const bool qualified =
      stillContainer || QList<QByteArray>{"png", "jpeg", "bmp", "tiff", "webp", "gif"}.contains(format);
  if (!qualified || (cachedPng && format != "png")) {
    reply.inspection.outcome = Outcome::Unsupported;
    reply.metadata.outcome = Outcome::Unsupported;
    reply.decoded.outcome = Outcome::Unsupported;
    reply.decoded.inspection.outcome = Outcome::Unsupported;
  } else if (request.operation == Operation::Inspect) {
    reply.inspection = HolonightImages::inspect(device, request.options.limits, cancelled,
                                                stillContainer ? OrientationPolicy::Apply : request.options.orientation,
                                                request.metadata);
  } else if (request.operation == Operation::Metadata) {
    reply.metadata = HolonightImages::readMetadata(device, request.options.limits, cancelled);
  } else {
    auto options = request.options;
    // Container transforms describe presentation geometry and are independent of EXIF.
    if (stillContainer) {
      options.orientation = OrientationPolicy::Apply;
    }
    reply.decoded = HolonightImages::decode(device, options, cancelled);
    if (stillContainer && reply.decoded.outcome == Outcome::Success) {
      auto& image = reply.decoded.image;
      const auto color = image.colorSpace();
      using Transfer = QColorSpace::TransferFunction;
      if (color.transferFunction() == Transfer::St2084 || color.transferFunction() == Transfer::Hlg) {
        reply.decoded.outcome = Outcome::Unsupported;
        image = {};
      } else if (color.isValid()) {
        image.convertToColorSpace(QColorSpace::SRgb);
      } else {
        image.setColorSpace(QColorSpace::SRgb);
      }
    }
  }
  return reply;
}
class SvgTransaction {
 public:
  SvgRenderResult execute(const Request& request, const QByteArray& bytes, int sequence, bool session) {
    if (!session && sequence == 0 && request.operation == Operation::SvgInspect) {
      renderer_ = std::make_unique<QSvgRenderer>();
      limits_ = request.options.limits;
      inspection_ = prepareSvg(*renderer_, bytes, cancelled_, SvgAnimation::Disabled);
      return {.inspection = inspection_, .image = {}};
    }
    if (session || sequence < 1 || sequence > 5 || rendered_ || request.operation != Operation::SvgRender ||
        !renderer_ || inspection_.outcome != Outcome::Success ||
        request.options.limits.inputBytes != limits_.inputBytes ||
        request.options.limits.decodedBytes != limits_.decodedBytes) {
      throw ProtocolError("invalid SVG transaction command sequence");
    }
    rendered_ = true;
    return renderPreparedSvg(*renderer_, inspection_,
                             {.bound = request.options.bound, .outputBytes = limits_.decodedBytes}, cancelled_);
  }

  [[nodiscard]] bool canDecodeCandidate(const Request& request, int sequence) const {
    return inspecting() && inspection_.outcome == Outcome::Success && !rendered_ && sequence >= 1 && sequence <= 4 &&
           !request.options.bound.isEmpty() && request.options.limits.decodedBytes <= limits_.decodedBytes;
  }
  [[nodiscard]] bool inspecting() const { return renderer_ != nullptr; }

 private:
  const std::atomic_bool cancelled_{false};
  std::unique_ptr<QSvgRenderer> renderer_;
  SvgInspection inspection_;
  bool rendered_ = false;
  Limits limits_{};
};
// Scope all transaction resources together; acknowledgement follows its destruction.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int serve(QFile& input, QFile& output, bool session = false, int transaction_id = 0) {
  QByteArray retainedBytes;
  SvgTransaction svg;
  bool transaction = false;
  bool sourceDecoded = false;
  int sequence = 0;
  int candidates = 0;
  QByteArray prefix;
  while (true) {
    const auto size = qFromBigEndian<quint32>((prefix + readExact(input, 4 - prefix.size())).constData());
    if ((size == 0U) || size > controlCeiling) {
      return 72;
    }
    qint64 count = 0;
    const auto record = parseControl(readExact(input, size));
    if (session) {
      integer(record, "sessionVersion", 1, 1);
      integer(record, "transactionId", transaction_id, transaction_id);
      integer(record, "sequence", sequence, sequence);
      if (record.contains("command")) {
        if (sequence == 0 || record.size() != 4 || record["command"] != "complete") {
          throw ProtocolError("invalid session completion command");
        }
        // Returning destroys source bytes, reply pixels, devices and readers.
        // The outer loop acknowledges only after this scope has been destroyed.
        return -sequence - 1;
      }
      if (!record.contains("transactionVersion")) {
        throw ProtocolError("session requires source transaction");
      }
    }
    auto request = parseRequest(record, count);
    if (sequence == 0) {
      transaction = record.contains("transactionVersion");
    }
    bool retained = false;
    if (transaction) {
      retained = transactionCommand(record, request, count, sequence, sourceDecoded, candidates, retainedBytes.size());
      sourceDecoded = retained;
    }
    auto bytes = retained ? retainedBytes : readExact(input, count);
    for (auto [name, length] : request.lengths.asKeyValueRange())
      request.resources.insert(name, readExact(input, length));
    if (transaction && sequence == 0) {
      retainedBytes = bytes;
    }
    Reply reply;
    if (svg.inspecting() && request.operation == Operation::Decode && svg.canDecodeCandidate(request, sequence)) {
      reply = execute(request, bytes, true);
    } else if (svg.inspecting() || request.operation == Operation::SvgInspect ||
               request.operation == Operation::SvgRender) {
      reply.svg = svg.execute(request, bytes, sequence, session || transaction);
    } else {
      reply = execute(request, bytes, transaction && sequence > 0 && !retained);
    }
    QByteArray pixels;
    auto control = replyControl(reply, request.operation, pixels);
    if (transaction) {
      control["transactionVersion"] = 1;
      control["sequence"] = sequence;
    }
    if (session) {
      control["sessionVersion"] = 1;
      control["transactionId"] = transaction_id;
    }
    const auto header = frame(control);
    if (output.write(header) != header.size() || output.write(pixels) != pixels.size() || !output.flush()) {
      return 73;
    }
    prefix = readExact(input, 1);
    if (!session && prefix == "A") {
      return 0;
    }
    if (!transaction && !svg.inspecting()) {
      return 78;
    }
    ++sequence;
  }
}
}  // namespace
// Keep the trusted gate and validation-only entrypoints adjacent to protocol dispatch.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int main(int argc, char** argv) {
  const std::span<char*> arguments(argv, static_cast<size_t>(argc) + 1);
  // The trusted launcher gate never interprets image bytes. Parent releases it
  // only after observing the scope's actual memory and swap limits.
  if (argc > 2 && QByteArray(arguments[1]) == "--gate") {
    pollfd descriptor{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
    char release = 0;
    if (poll(&descriptor, 1, 15000) != 1 || ::read(STDIN_FILENO, &release, 1) != 1 || release != 'G') {
      return 70;
    }
    execv(arguments[2], arguments.subspan(2).data());
    return 71;
  }
  QCoreApplication app(argc, argv);
  if (argc == 2 && QByteArray(arguments[1]) == "--gif-protocol-version") {
    std::fputs("1\n", stdout);
    return 0;
  }
  if (argc == 2 && (QByteArray(arguments[1]) == "--svg-linked-resources-version" ||
                    QByteArray(arguments[1]) == "--svg-viewport-version")) {
    std::fputs("1\n", stdout);
    return 0;
  }
  if (argc == 2 && QByteArray(arguments[1]) == "--svg-cached-png-version") {
    std::fputs("1\n", stdout);
    return 0;
  }
  if (argc == 2 && QByteArray(arguments[1]) == "--svg-protocol-version") {
    std::println("{}", svgProtocol);
    return 0;
  }
  if (argc == 2 && QByteArray(arguments[1]) == "--session-protocol-version") {
    std::fputs("1\n", stdout);
    return 0;
  }
  if (argc == 3 &&
      (QByteArray(arguments[1]) == "--verify-runtime" || QByteArray(arguments[1]) == "--verify-protected-runtime")) {
    try {
      const auto root = QString::fromLocal8Bit(arguments[2]);
      if (QByteArray(arguments[1]) == "--verify-protected-runtime") {
        verifyProtectedRuntime(root);
      }
      verifyRuntime(root);
      return 0;
    } catch (...) {
      return 77;
    }
  }
  QCoreApplication::setLibraryPaths({"/usr/lib/qt6/plugins"});
  QImageReader::setAllocationLimit(qtAllocationMiB);
  try {
    QFile input;
    QFile output;
    if (!input.open(stdin, QIODevice::ReadOnly) || !output.open(stdout, QIODevice::WriteOnly)) {
      return 75;
    }
    if (output.write("R", 1) != 1 || !output.flush()) {
      return 76;
    }
    if (argc == 2 && QByteArray(arguments[1]) == "--gif") {
      return serveGif(input, output, readExact);
    }
    const bool session = argc == 2 && QByteArray(arguments[1]) == "--session";
    if (!session) {
      return serve(input, output);
    }
    const auto readiness = frame(QJsonObject{{"sessionVersion", 1}, {"command", "ready"}});
    if (output.write(readiness) != readiness.size() || !output.flush()) {
      return 76;
    }
    for (int transaction_id = 1; transaction_id < INT_MAX; ++transaction_id) {
      const auto completed = serve(input, output, true, transaction_id);
      if (completed >= 0) {
        return completed;
      }
      const auto acknowledgement = frame(QJsonObject{
          {"sessionVersion", 1},
          {"transactionId", transaction_id},
          {"sequence", -completed - 1},
          {"command", "completed"},
      });
      if (output.write(acknowledgement) != acknowledgement.size() || !output.flush()) {
        return 73;
      }
    }
    return 78;

  } catch (const std::exception&) {
    return 74;
  }
}
