// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/isolated/gif-protocol.h"
#include "../src/isolated/protocol.h"
#include "../src/svg_p.h"

#include <QBuffer>
#include <QColorSpace>
#include <QJsonArray>

#include <array>
#include <gtest/gtest.h>
using namespace HolonightImages;
using namespace HolonightImages::Isolation;
namespace {
const Request request{
    .operation = Operation::Decode,
    .options =
        {
            .limits =
                {
                    .inputBytes = 1048576,
                    .sourcePixels = 100000,
                    .sourceExtent = 1000,
                    .decodedBytes = 1048576,
                    .metadataBytes = 1024,
                    .tiffMetadataBytes = 1024,
                    .metadataRecords = 100,
                },
            .bound = {},
            .orientation = OrientationPolicy::Apply,
        },
    .metadata = true,
};
Reply source(QImage image) {
  Reply reply;
  reply.decoded.image = std::move(image);
  reply.decoded.inspection.sourceSize = reply.decoded.image.size();
  reply.decoded.inspection.orientedSize = reply.decoded.image.size();
  return reply;
}
}  // namespace
TEST(IsolatedProtocol, PreservesAllSupportedFormatsAndMetadata) {
  for (int format = 1; format < QImage::NImageFormats; ++format) {
    if (pixelDepth(format) == 0) {
      continue;
    }
    QImage image(3, 2, QImage::Format(format));
    image.fill(0);
    if (image.depth() == 1) {
      image.setColorTable({qRgba(1, 2, 3, 4), qRgba(5, 6, 7, 8)});
    }
    if (format == QImage::Format_Indexed8) {
      image.setColorTable({qRgba(12, 34, 56, 78)});
    }
    image.setDotsPerMeterX(1234);
    image.setDotsPerMeterY(5678);
    image.setOffset({-7, 11});
    image.setDevicePixelRatio(2.5);
    image.setText("author", "example");
    for (int color = 0; color <= QColorSpace::Bt2100Hlg; ++color) {
      image.setColorSpace((color != 0) ? QColorSpace(QColorSpace::NamedColorSpace(color)) : QColorSpace());
      auto reply = source(image);
      QByteArray pixels;
      auto control = replyControl(reply, Operation::Decode, pixels);
      auto output = parseReply(control, pixels, request).decoded.image;
      ASSERT_EQ(output, image) << format << "/" << color;
      EXPECT_EQ(output.format(), image.format());
      EXPECT_EQ(output.colorTable(), image.colorTable());
      EXPECT_EQ(output.colorSpace(), image.colorSpace());
      EXPECT_EQ(output.offset(), image.offset());
      EXPECT_EQ(output.devicePixelRatio(), 2.5);
      EXPECT_EQ(output.dotsPerMeterX(), 1234);
      EXPECT_EQ(output.dotsPerMeterY(), 5678);
      EXPECT_EQ(output.text("author"), "example");
    }
  }
}
TEST(IsolatedProtocol, RejectsCustomColorWithoutConversion) {
  QImage image(1, 1, QImage::Format_RGBA64);
  image.fill(Qt::red);
  image.setColorSpace(QColorSpace(QColorSpace::Primaries::SRgb, QColorSpace::TransferFunction::Gamma, 1.7));
  ASSERT_TRUE(image.colorSpace().isValid());
  auto reply = source(image);
  QByteArray pixels;
  auto control = replyControl(reply, Operation::Decode, pixels);
  const auto output = parseReply(control, pixels, request).decoded;
  EXPECT_EQ(output.outcome, Outcome::Unsupported);
  EXPECT_TRUE(output.image.isNull());
  EXPECT_TRUE(pixels.isEmpty());
}
TEST(IsolatedProtocol, RejectsMalformedLayoutsWithoutPartialImage) {
  QImage image(3, 2, QImage::Format_RGBA64);
  image.fill(Qt::red);
  auto reply = source(image);
  QByteArray pixels;
  const auto original = replyControl(reply, Operation::Decode, pixels);
  for (const auto* key : {
           "version",
           "operation",
           "bytes",
           "width",
           "height",
           "stride",
           "format",
           "color",
           "dpr",
           "palette",
           "text",
           "inspection",
           "outcome",
       }) {
    auto record = original;
    record.remove(key);
    EXPECT_THROW(parseReply(record, pixels, request), ProtocolError) << key;
    record = original;
    record[key] = -100;
    EXPECT_THROW(parseReply(record, pixels, request), ProtocolError) << key;
    record = original;
    record[key] = 1e30;
    EXPECT_THROW(parseReply(record, pixels, request), ProtocolError) << key;
  }
  auto inconsistent = original;
  auto inspection = inconsistent["inspection"].toObject();
  inspection["outcome"] = static_cast<int>(Outcome::ResourceLimit);
  inconsistent["inspection"] = inspection;
  EXPECT_THROW(parseReply(inconsistent, pixels, request), ProtocolError);
  EXPECT_THROW(parseReply(original, pixels.first(pixels.size() - 1), request), ProtocolError);
  auto limited = request;
  limited.options.limits.decodedBytes = pixels.size() - 1;
  EXPECT_THROW(parseReply(original, pixels, limited), ProtocolError);
  limited = request;
  limited.options.bound = {1, 1};
  EXPECT_THROW(parseReply(original, pixels, limited), ProtocolError);
  EXPECT_THROW(parseControl("{} garbage"), ProtocolError);
}
TEST(IsolatedProtocol, StructuredMetadataRoundTrip) {
  Reply reply;
  reply.metadata.facts = {
      .make = "make",
      .model = "model",
      .lens = "lens",
      .aperture = 1.4,
      .exposureSeconds = 0.003,
      .focalLengthMm = 45.0,
      .iso = 400,
      .latitude = 50.25,
      .longitude = -30.125,
      .altitudeMeters = 42.5,
  };
  QByteArray pixels;
  auto control = replyControl(reply, Operation::Metadata, pixels);
  auto metadataRequest = request;
  metadataRequest.operation = Operation::Metadata;
  EXPECT_EQ(parseReply(control, pixels, metadataRequest).metadata.facts, reply.metadata.facts);
}

TEST(GifProtocol, RejectsMalformedRepliesBeforeReadingPixels) {
  const Limits limits{
      .inputBytes = 1024,
      .sourcePixels = 16,
      .sourceExtent = 4,
      .decodedBytes = 64,
      .metadataBytes = 0,
      .tiffMetadataBytes = 0,
      .metadataRecords = 0,
  };
  const GifInfo info{.outcome = Outcome::Success, .canvas = QSize(2, 2), .loopDeclaration = 0};
  const QJsonObject frame{{"gifProtocol", 1}, {"sequence", 1}, {"outcome", "frame"}, {"delay", 0}, {"bytes", 16}};
  EXPECT_EQ(gifPayloadSize(frame, GifCommand::Frame, limits, info), 16);
  auto invalid = frame;
  invalid["bytes"] = 17;
  EXPECT_THROW(gifPayloadSize(invalid, GifCommand::Frame, limits, info), ProtocolError);
  invalid = frame;
  invalid["delay"] = 655351;
  EXPECT_THROW(gifPayloadSize(invalid, GifCommand::Frame, limits, info), ProtocolError);
  invalid = frame;
  invalid["outcome"] = "end";
  EXPECT_THROW(gifPayloadSize(invalid, GifCommand::Frame, limits, info), ProtocolError);
  const QJsonObject opened{
      {"gifProtocol", 1}, {"sequence", 1}, {"outcome", "opened"}, {"width", 2},
      {"height", 2},      {"loop", 1},     {"bytes", 0},
  };
  EXPECT_THROW(gifPayloadSize(opened, GifCommand::Restart, limits, info), ProtocolError);
}

TEST(SvgProtocol, ValidatesControlsBeforeReadingPixels) {
  auto command = request;
  command.operation = Operation::Svg;
  command.options.bound = {8, 8};
  command.options.limits.inputBytes = 1024;
  command.options.limits.decodedBytes = 128;
  const auto input = requestControl(command, 1);
  qint64 count = 0;
  EXPECT_EQ(parseRequest(input, count).options.bound, command.options.bound);
  EXPECT_EQ(count, 1);
  for (const auto* key : {"svgProtocol", "input", "decoded", "width", "height", "bytes"}) {
    auto invalid = input;
    invalid[key] = -1;
    EXPECT_THROW(parseRequest(invalid, count), ProtocolError) << key;
  }
  auto session = input;
  session["sessionVersion"] = 1;
  EXPECT_THROW(parseRequest(session, count), ProtocolError);

  Reply reply;
  reply.svg.inspection = {
      .outcome = Outcome::Success,
      .facts = {.defaultSize = {7.5, 3.75}, .viewBox = {1, 2, 10, 5}, .documentSize = {7.5, 3.75}},
  };
  reply.svg.image = QImage(8, 4, QImage::Format_ARGB32_Premultiplied);
  reply.svg.image.fill(QColor(0, 200, 100, 128));
  QByteArray pixels;
  const auto control = replyControl(reply, Operation::Svg, pixels);
  EXPECT_EQ(replyPayloadSize(control, command), 128);
  const auto image = parseReply(control, pixels, command).svg.image;
  EXPECT_EQ(image, reply.svg.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied));
  for (const auto* key : {
           "operation",
           "svgProtocol",
           "outcome",
           "reason",
           "bytes",
           "defaultWidth",
           "viewY",
           "documentHeight",
           "width",
           "height",
           "stride",
           "format",
       }) {
    auto invalid = control;
    invalid.remove(key);
    EXPECT_THROW(replyPayloadSize(invalid, command), ProtocolError) << key;
  }
  const std::array<std::pair<const char*, int>, 10> mutations{
      {
          {"operation", 2},
          {"svgProtocol", 1},
          {"outcome", 1},
          {"reason", 1},
          {"bytes", 127},
          {"documentHeight", 4},
          {"width", 7},
          {"height", 5},
          {"stride", 36},
          {"format", QImage::Format_RGBA8888},
      },
  };
  for (auto [key, value] : mutations) {
    auto invalid = control;
    invalid[key] = value;
    EXPECT_THROW(replyPayloadSize(invalid, command), ProtocolError) << key;
  }
  command.options.limits.decodedBytes--;
  EXPECT_THROW(replyPayloadSize(control, command), ProtocolError);
  reply.svg.inspection = {.outcome = Outcome::Unsupported, .resourceReason = SvgResourceReason::LocalImageReference};
  const auto error = replyControl(reply, Operation::Svg, pixels);
  EXPECT_EQ(replyPayloadSize(error, command), 0);
  EXPECT_TRUE(pixels.isEmpty());
  EXPECT_EQ(parseReply(error, pixels, command).svg.inspection.resourceReason, SvgResourceReason::LocalImageReference);
}

TEST(LinkedSvg, ValidatesAggregateAndDiscoveryReplies) {
  auto command = request;
  command.operation = Operation::LinkedSvg;
  command.options.bound = {1, 1};
  auto record = requestControl(command, 1);
  qint64 size = 0;
  auto entry = QJsonObject{{"name", "a"}, {"bytes", byteCeiling - 1}};
  record["resources"] = QJsonArray{entry};
  EXPECT_NO_THROW(parseRequest(record, size));
  record["bytes"] = 2;
  EXPECT_THROW(parseRequest(record, size), ProtocolError);
  command.operation = Operation::SvgDiscover;
  Reply reply;
  reply.discovery.outcome = Outcome::Success;
  QByteArray data;
  auto control = replyControl(reply, command.operation, data);
  for (auto names : {QJsonArray{"a", "a"}, QJsonArray{"a", "a/b"}, QJsonArray{"../a"}, QJsonArray{1}}) {
    control["names"] = names;
    EXPECT_THROW(parseReply(control, {}, command), ProtocolError);
  }
  control["names"] = QJsonArray{"a"};
  control["outcome"] = int(Outcome::ResourceLimit);
  EXPECT_THROW(parseReply(control, {}, command), ProtocolError);
  control["outcome"] = int(Outcome::Success);
  control["bytes"] = 1;
  EXPECT_THROW(parseReply(control, "a", command), ProtocolError);
}

TEST(LinkedSvg, ExactControlAndViewportCeilings) {
  QJsonObject control{{"text", ""}};
  const auto space = controlCeiling - (frame(control).size() - 4);
  control["text"] = QString(space, 'a');
  EXPECT_EQ(frame(control).size(), controlCeiling + 4);
  control["text"] = QString(space + 1, 'a');
  EXPECT_THROW(frame(control), ProtocolError);
  auto command = request;
  command.operation = Operation::LinkedViewport;
  command.options.limits.decodedBytes = byteCeiling;
  command.options.bound = {8192, 8192};
  EXPECT_TRUE(validViewport(command));
  command.options.bound = {8192, 8193};
  EXPECT_FALSE(validViewport(command));
}

TEST(LinkedSvg, RepeatedReferencesChargeDecodedAndSerializedBytes) {
  auto encode = [](int side) {
    QImage image(side, side, QImage::Format_ARGB32);
    image.fill(Qt::red);
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return buffer.data();
  };
  const QByteArray source = "<svg>" + QByteArray("<image href='a'/>").repeated(256) + "</svg>";
  QStringList names;
  SvgResources resources;
  auto prepare = [&](QByteArray& doc) { return prepareLinkedSvg(doc, names, &resources).outcome; };
  resources["a"] = encode(512);
  auto doc = source;
  ASSERT_EQ(prepare(doc), Outcome::Success);
  resources["a"] = encode(513);
  doc = source;
  EXPECT_EQ(prepare(doc), Outcome::ResourceLimit);
  // Determine the serializer overhead independently of Qt's XML declaration.
  auto& data = resources["a"];
  data = encode(1);
  doc = source;
  ASSERT_EQ(prepare(doc), Outcome::Success);
  auto overhead = doc.size() - 256 * data.toBase64().size();
  auto groups = (byteCeiling - overhead) / (4 * 256);
  data.append(QByteArray(groups * 3 - data.size(), ' '));
  auto padding = byteCeiling - overhead - groups * 4 * 256;
  auto sized = [&](qsizetype extra) { return QByteArray("<svg>") + QByteArray(padding + extra, ' ') + source.mid(5); };
  doc = sized(1);
  EXPECT_EQ(prepare(doc), Outcome::ResourceLimit);
  doc = sized(0);
  ASSERT_EQ(prepare(doc), Outcome::Success);
  EXPECT_EQ(doc.size(), byteCeiling);
}
