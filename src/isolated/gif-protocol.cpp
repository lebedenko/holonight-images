// SPDX-License-Identifier: GPL-3.0-or-later
#include "gif-protocol.h"

#include <cstring>

namespace HolonightImages::Isolation {
const char* gifCommandName(GifCommand command) {
  switch (command) {
    case GifCommand::Open:
      return "open";
    case GifCommand::Frame:
      return "frame";
    case GifCommand::Restart:
      return "restart";
  }
  throw ProtocolError("invalid GIF command");
}

bool validGifCanvas(QSize canvas, const Limits& limits) {
  return !canvas.isEmpty() && qMax(canvas.width(), canvas.height()) <= qMin(limits.sourceExtent, gifExtentCeiling) &&
         static_cast<qint64>(canvas.width()) * canvas.height() <= qMin(limits.sourcePixels, gifPixelCeiling) &&
         static_cast<qint64>(canvas.width()) * canvas.height() * 4 <= qMin(limits.decodedBytes, byteCeiling);
}

qint64 gifPayloadSize(const QJsonObject& control, GifCommand command, const Limits& limits, const GifInfo& info) {
  const auto outcome = control["outcome"];
  const auto bytes = integer(control, "bytes", 0, byteCeiling);
  const bool statusOnly = outcome == "damaged" || (command == GifCommand::Open && outcome == "limit") ||
                          (command == GifCommand::Frame && outcome == "end");
  if (statusOnly) {
    if (bytes != 0 || control.size() != 4) {
      throw ProtocolError("unexpected GIF status payload");
    }
    return 0;
  }
  if (command == GifCommand::Frame && outcome == "frame") {
    const auto delay = integer(control, "delay", 0, 655350);
    if (!validGifCanvas(info.canvas, limits) ||
        bytes != static_cast<qint64>(info.canvas.width()) * info.canvas.height() * 4 || control.size() != 5 ||
        delay % 10 != 0) {
      throw ProtocolError("invalid GIF frame payload");
    }
    return bytes;
  }
  if (command == GifCommand::Frame || outcome != "opened") {
    throw ProtocolError("invalid GIF outcome");
  }
  const QSize canvas(static_cast<int>(integer(control, "width", 1, gifExtentCeiling)),
                     static_cast<int>(integer(control, "height", 1, gifExtentCeiling)));
  if (!control["loop"].isNull()) {
    integer(control, "loop", 0, 65535);
  }
  if (bytes != 0 || control.size() != 7 || !validGifCanvas(canvas, limits)) {
    throw ProtocolError("invalid GIF canvas");
  }
  const int originalLoop = info.loopDeclaration ? *info.loopDeclaration : -1;
  if (command == GifCommand::Restart && (canvas != info.canvas || control["loop"].toInt(-1) != originalLoop)) {
    throw ProtocolError("GIF restart changed source facts");
  }
  return 0;
}

GifReply parseGifReply(const QJsonObject& control, const QByteArray& pixels, GifCommand command, const GifInfo& info) {
  GifReply reply;
  const auto outcome = control["outcome"];
  if (command == GifCommand::Frame) {
    if (outcome == "end") {
      reply.frame.status = GifFrameStatus::End;
    } else if (outcome == "frame") {
      QImage image(info.canvas, QImage::Format_RGBA8888_Premultiplied);
      if (image.isNull() || image.sizeInBytes() != pixels.size()) {
        throw ProtocolError("GIF frame allocation failed");
      }
      std::memcpy(image.bits(), pixels.constData(), static_cast<size_t>(pixels.size()));
      reply.frame = {
          .status = GifFrameStatus::Frame,
          .image = std::move(image),
          .delayMilliseconds = control["delay"].toInt(),
      };
    }
  } else if (outcome == "opened") {
    reply.info.outcome = Outcome::Success;
    reply.info.canvas = QSize(control["width"].toInt(), control["height"].toInt());
    if (!control["loop"].isNull()) {
      reply.info.loopDeclaration = static_cast<quint16>(control["loop"].toInt());
    }
  } else if (outcome == "limit") {
    reply.info.outcome = Outcome::ResourceLimit;
  }
  return reply;
}
}  // namespace HolonightImages::Isolation
