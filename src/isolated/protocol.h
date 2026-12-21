// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "limits.h"

#include <QJsonObject>
#include <QTransform>

#include <holonight_images/isolated.h>
#include <stdexcept>

namespace HolonightImages::Isolation {
constexpr qint64 controlCeiling = 65536;
struct ProtocolError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
enum class Operation : unsigned char {
  Inspect,
  Metadata,
  Decode,
  Svg,
  SvgInspect,
  SvgRender,
  SvgViewport,
  SvgDiscover,
  LinkedSvg,
  LinkedViewport
};
constexpr bool isViewport(Operation op) { return op == Operation::SvgViewport || op == Operation::LinkedViewport; }
constexpr bool isLinked(Operation op) { return op >= Operation::SvgDiscover; }
constexpr int svgProtocol = 2;
constexpr bool isSvg(Operation operation) { return operation >= Operation::Svg; }
struct Request {
  Operation operation = Operation::Inspect;
  DecodeOptions options;
  bool metadata{};
  QTransform document_to_device{};
  SvgResources resources{};
  QMap<QString, qint64> lengths{};
};
bool validViewport(const Request& request);
struct Reply {
  Inspection inspection;
  MetadataResult metadata;
  DecodeResult decoded;
  SvgRenderResult svg;
  SvgResourceDiscovery discovery{};
};
QJsonObject requestControl(const Request& request, qint64 bytes);
Request parseRequest(const QJsonObject& record, qint64& bytes);
QJsonObject replyControl(Reply& reply, Operation operation, QByteArray& pixels);
qint64 replyPayloadSize(const QJsonObject& record, const Request& request, const SvgInspection* inspected = nullptr);
Reply parseReply(const QJsonObject& record, const QByteArray& pixels, const Request& request);
qint64 integer(const QJsonObject& record, const char* key, qint64 low, qint64 high);
QJsonObject parseControl(const QByteArray& bytes);
QByteArray frame(const QJsonObject& record);
int pixelDepth(int format);
}  // namespace HolonightImages::Isolation
