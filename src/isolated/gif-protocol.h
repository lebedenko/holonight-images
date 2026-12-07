// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "protocol.h"

namespace HolonightImages::Isolation {
constexpr qint64 gifPixelCeiling = 64'000'000;
constexpr int gifExtentCeiling = 32768;
enum class GifCommand : unsigned char { Open, Frame, Restart };
struct GifReply {
  GifInfo info;
  GifFrame frame;
};
const char* gifCommandName(GifCommand command);
bool validGifCanvas(QSize canvas, const Limits& limits);
qint64 gifPayloadSize(const QJsonObject& control, GifCommand command, const Limits& limits, const GifInfo& info);
GifReply parseGifReply(const QJsonObject& control, const QByteArray& pixels, GifCommand command, const GifInfo& info);
}  // namespace HolonightImages::Isolation
