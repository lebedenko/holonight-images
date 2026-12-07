// SPDX-License-Identifier: GPL-3.0-or-later
#include "gif-worker.h"

#include <QImage>
#include <QRect>
#include <QtEndian>

#ifdef HN_TEST_PAUSE_GIF_SCANLINE
#include <csignal>
#endif
#include <algorithm>
#include <array>
#include <cstring>
#include <gif_lib.h>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace HolonightImages::Isolation {
namespace {
// The qualified structural scan bounds traversal and reads loop declarations without decompressing pixels.
class StructuralScan {
 public:
  explicit StructuralScan(QByteArrayView source) : source_(source) {}

  std::optional<GifInfo> scan() {
    if (!take(13) || (source_.first(6) != "GIF87a" && source_.first(6) != "GIF89a")) {
      return std::nullopt;
    }
    const QSize canvas(word(6), word(8));
    if (canvas.isEmpty() || !palette(byte(10))) {
      return std::nullopt;
    }
    while (pos_ < source_.size() && ++blocks_ <= blockLimit) {
      switch (byte(pos_++)) {
        case 0x3b:
          if (pos_ != source_.size()) {
            return std::nullopt;
          }
          return GifInfo{.outcome = Outcome::Success, .canvas = canvas, .loopDeclaration = declaration_};
        case 0x2c:
          if (!image()) {
            return std::nullopt;
          }
          break;
        case 0x21:
          if (!take(1) || !subblocks(byte(pos_ - 1))) {
            return std::nullopt;
          }
          break;
        default:
          return std::nullopt;
      }
    }
    return std::nullopt;
  }

 private:
  static constexpr unsigned blockLimit = 65536;
  bool take(qsizetype count) {
    if (count > source_.size() - pos_) {
      return false;
    }
    pos_ += count;
    return true;
  }
  [[nodiscard]] unsigned byte(qsizetype offset) const { return static_cast<unsigned char>(source_[offset]); }
  [[nodiscard]] int word(qsizetype offset) const { return static_cast<int>(byte(offset) | (byte(offset + 1) << 8)); }
  bool palette(unsigned packed) { return (packed & 128) == 0 || take(3LL << ((packed & 7) + 1)); }

  bool image() {
    const auto descriptor = pos_;
    if (!take(9) || word(descriptor + 4) == 0 || word(descriptor + 6) == 0 || !palette(byte(descriptor + 8)) ||
        !take(1)) {
      return false;
    }
    const auto codeSize = byte(pos_ - 1);
    return codeSize >= 2 && codeSize <= 8 && subblocks();
  }

  static unsigned extensionHeaderSize(unsigned label) {
    switch (label) {
      case 0xff:
        return 11;
      case 0xf9:
        return 4;
      case 0x01:
        return 12;
      default:
        return 0;
    }
  }

  bool loopDeclaration(qsizetype start, unsigned length) {
    if (length != 3 || byte(start) != 1) {
      return false;
    }
    const auto value = static_cast<quint16>(word(start + 1));
    if (declaration_ && *declaration_ != value) {
      return false;
    }
    declaration_ = value;
    return true;
  }

  bool subblocks(std::optional<unsigned> extension = {}) {
    const auto label = extension.value_or(0);
    const auto headerSize = extensionHeaderSize(label);
    bool loop = false;
    for (unsigned index = 0; ++blocks_ <= blockLimit && take(1); ++index) {
      const auto length = byte(pos_ - 1);
      if (length == 0) {
        return (headerSize == 0 || index != 0) && (label != 0xf9 || index == 1) && (!loop || index == 2);
      }
      const auto start = pos_;
      if (!take(length) || (extension && (extension_bytes_ += length) > 1024 * 1024)) {
        return false;
      }
      if (index == 0) {
        if (headerSize != 0 && length != headerSize) {
          return false;
        }
        const auto data = source_.sliced(start, length);
        loop = label == 0xff && (data == "NETSCAPE2.0" || data == "ANIMEXTS1.0");
      } else if (loop && (index != 1 || !loopDeclaration(start, length))) {
        return false;
      }
    }
    return false;
  }

  QByteArrayView source_;
  qsizetype pos_ = 0;
  unsigned blocks_ = 0;
  qsizetype extension_bytes_ = 0;
  std::optional<quint16> declaration_;
};

constexpr GraphicsControlBlock DefaultControl{
    .DisposalMode = 0,
    .UserInputFlag = false,
    .DelayTime = 0,
    .TransparentColor = NO_TRANSPARENT_COLOR,
};
constexpr quint32 Transparent = 0;

quint32 rgba(const GifColorType& color) {
  return qToBigEndian((static_cast<quint32>(color.Red) << 24) | (static_cast<quint32>(color.Green) << 16) |
                      (static_cast<quint32>(color.Blue) << 8) | 255U);
}

void closeGif(GifFileType* gif) { DGifCloseFile(gif, nullptr); }

class Session {
 public:
  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;
  ~Session() = default;

  QJsonObject load(QByteArray bytes, const Limits& limits) {
    bytes_ = std::move(bytes);
    const auto info = StructuralScan(bytes_).scan();
    if (!info) {
      return error();
    }
    if (!validGifCanvas(info->canvas, limits)) {
      return {{"outcome", "limit"}};
    }
    info_ = *info;
    return restart();
  }

  QJsonObject restart() {
    decoder_.reset();
    offset_ = 0;
    canvas_ = {};
    saved_ = {};
    previous_ = {};
    control_ = DefaultControl;
    state_ = State::Error;
    decoder_.reset(DGifOpen(this, read, nullptr));
    if (!decoder_ || QSize(decoder_->SWidth, decoder_->SHeight) != info_.canvas) {
      return error();
    }
    state_ = State::Ready;
    return {
        {"outcome", "opened"},
        {"width", info_.canvas.width()},
        {"height", info_.canvas.height()},
        {"loop", info_.loopDeclaration ? QJsonValue(*info_.loopDeclaration) : QJsonValue(QJsonValue::Null)},
    };
  }

  QJsonObject next() {
    if (state_ == State::End) {
      return {{"outcome", "end"}};
    }
    if (state_ == State::Error) {
      return {{"outcome", "damaged"}};
    }
    auto control = DefaultControl;
    while (true) {
      GifRecordType record = UNDEFINED_RECORD_TYPE;
      if (DGifGetRecordType(decoder_.get(), &record) != GIF_OK) {
        return error();
      }
      switch (record) {
        case TERMINATE_RECORD_TYPE:
          if (canvas_.isNull()) {
            return error();
          }
          state_ = State::End;
          return {{"outcome", "end"}};
        case EXTENSION_RECORD_TYPE:
          if (!extension(control)) {
            return error();
          }
          break;
        case IMAGE_DESC_RECORD_TYPE:
          if (!frame(control)) {
            return error();
          }
          if (decoder_->SavedImages != nullptr) {
            throw ProtocolError("GIFLIB retained frame bookkeeping");
          }
          return {{"outcome", "frame"}, {"delay", control.DelayTime * 10}};
        default:
          return error();
      }
    }
  }

  [[nodiscard]] const QImage& canvas() const { return canvas_; }

 private:
  enum class State : unsigned char { Error, Ready, End };

  static int read(GifFileType* gif, GifByteType* output, int requested) {
    auto& session = *static_cast<Session*>(gif->UserData);
#ifdef HN_TEST_PAUSE_GIF_SCANLINE
    if (session.reading_row_) {
      std::raise(SIGSTOP);
    }
#endif
    const auto count = std::min<qsizetype>(requested, session.bytes_.size() - session.offset_);
    std::memcpy(output,
                std::span(session.bytes_.constData(), static_cast<size_t>(session.bytes_.size()))
                    .subspan(static_cast<size_t>(session.offset_))
                    .data(),
                static_cast<size_t>(count));
    session.offset_ += count;
    return static_cast<int>(count);
  }

  QJsonObject error() {
    state_ = State::Error;
    return {{"outcome", "damaged"}};
  }

  bool extension(GraphicsControlBlock& control) {
    int label = 0;
    GifByteType* block = nullptr;
    if (DGifGetExtension(decoder_.get(), &label, &block) != GIF_OK) {
      return false;
    }
    if (label == GRAPHICS_EXT_FUNC_CODE &&
        (block == nullptr || *block != 4 ||
         DGifExtensionToGCB(*block, std::span(block, 5).subspan(1).data(), &control) != GIF_OK)) {
      return false;
    }
    // Plain text is a rendering block with no raster compositor.
    if (label == PLAINTEXT_EXT_FUNC_CODE) {
      return false;
    }
    while (block != nullptr) {
      if (DGifGetExtensionNext(decoder_.get(), &block) != GIF_OK) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] quint32 background(const GraphicsControlBlock& control) const {
    const auto* map = decoder_->SColorMap;
    const int index = decoder_->SBackGroundColor;
    if (control.TransparentColor != NO_TRANSPARENT_COLOR || (map == nullptr) || index < 0 || index >= map->ColorCount) {
      return Transparent;
    }
    return rgba(std::span(map->Colors, static_cast<size_t>(map->ColorCount))[static_cast<size_t>(index)]);
  }

  std::span<quint32> canvasRow(int row) {
    // QImage's 32-bit scanlines are aligned to 32 bits.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return {reinterpret_cast<quint32*>(canvas_.scanLine(row)), static_cast<size_t>(canvas_.width())};
  }

  void dispose() {
    const auto left = static_cast<size_t>(previous_.left());
    const auto width = static_cast<size_t>(previous_.width());
    if (control_.DisposalMode == DISPOSE_BACKGROUND) {
      const auto color = background(control_);
      for (int row = previous_.top(); row <= previous_.bottom(); ++row) {
        std::ranges::fill(canvasRow(row).subspan(left, width), color);
      }
    } else if (control_.DisposalMode == DISPOSE_PREVIOUS) {
      for (int row = 0; row < previous_.height(); ++row) {
        std::memcpy(canvasRow(previous_.y() + row).subspan(left, width).data(), saved_.constScanLine(row),
                    width * sizeof(quint32));
      }
    }
    saved_ = {};
  }

  bool prepareFrame(const GraphicsControlBlock& control, const GifImageDesc& image) {
    if (canvas_.isNull()) {
      canvas_ = QImage(decoder_->SWidth, decoder_->SHeight, QImage::Format_RGBA8888_Premultiplied);
      if (canvas_.isNull()) {
        return false;
      }
      canvas_.fill(background(control));
    } else {
      dispose();
    }
    previous_ = QRect(image.Left, image.Top, image.Width, image.Height);
    control_ = control;
    if (control.DisposalMode == DISPOSE_PREVIOUS) {
      saved_ = canvas_.copy(previous_);
      if (saved_.isNull()) {
        return false;
      }
    }
    row_.resize(static_cast<size_t>(image.Width));
    return true;
  }

  bool drawRow(int row, const GifImageDesc& image, const ColorMapObject& map) {
#ifdef HN_TEST_PAUSE_GIF_SCANLINE
    reading_row_ = true;
#endif
    const auto status = DGifGetLine(decoder_.get(), row_.data(), image.Width);
#ifdef HN_TEST_PAUSE_GIF_SCANLINE
    reading_row_ = false;
#endif
    if (status != GIF_OK) {
      return false;
    }
    auto output = canvasRow(image.Top + row).subspan(static_cast<size_t>(image.Left), row_.size());
    const std::span colors(map.Colors, static_cast<size_t>(map.ColorCount));
    for (size_t column = 0; column < row_.size(); ++column) {
      const int index = row_[column];
      if (index >= map.ColorCount) {
        return false;
      }
      if (index != control_.TransparentColor) {
        output[column] = rgba(colors[static_cast<size_t>(index)]);
      }
    }
    return true;
  }

  bool frame(const GraphicsControlBlock& control) {
    // GetImageHeader leaves SavedImages empty. GetImageDesc appends per-frame metadata.
    if (DGifGetImageHeader(decoder_.get()) != GIF_OK) {
      return false;
    }
    const auto& image = decoder_->Image;
    if (image.Left < 0 || image.Top < 0 || image.Width <= 0 || image.Height <= 0 ||
        image.Left + image.Width > decoder_->SWidth || image.Top + image.Height > decoder_->SHeight) {
      return false;
    }
    const auto* map = image.ColorMap != nullptr ? image.ColorMap : decoder_->SColorMap;
    if (map == nullptr || control.TransparentColor >= map->ColorCount || !prepareFrame(control, image)) {
      return false;
    }
    if (image.Interlace) {
      constexpr std::array<std::pair<int, int>, 4> passes{{{0, 8}, {4, 8}, {2, 4}, {1, 2}}};
      for (const auto& [offset, step] : passes) {
        for (int row = offset; row < image.Height; row += step) {
          if (!drawRow(row, image, *map)) {
            return false;
          }
        }
      }
    } else {
      for (int row = 0; row < image.Height; ++row) {
        if (!drawRow(row, image, *map)) {
          return false;
        }
      }
    }
    return true;
  }

  QByteArray bytes_;
  GifInfo info_;
  qsizetype offset_ = 0;
  std::unique_ptr<GifFileType, decltype(&closeGif)> decoder_{nullptr, closeGif};
  QImage canvas_;
  QImage saved_;
  QRect previous_;
  GraphicsControlBlock control_ = DefaultControl;
  std::vector<GifPixelType> row_;
  State state_ = State::Error;
#ifdef HN_TEST_PAUSE_GIF_SCANLINE
  bool reading_row_ = false;
#endif
};
}  // namespace

int serveGif(QFile& input, QFile& output, const std::function<QByteArray(QFile&, qint64)>& read) {
  const auto ready = frame({{"gifProtocol", 1}, {"command", "ready"}});
  if (output.write(ready) != ready.size() || !output.flush()) {
    return 73;
  }
  Session session;
  for (int sequence = 0; sequence < INT_MAX; ++sequence) {
    const auto length = qFromBigEndian<quint32>(read(input, 4).constData());
    if (length == 0 || length > controlCeiling) {
      throw ProtocolError("GIF control limit");
    }
    const auto control = parseControl(read(input, length));
    integer(control, "gifProtocol", 1, 1);
    integer(control, "sequence", sequence, sequence);
    const auto command = control["command"];
    QJsonObject reply;
    if (sequence == 0 && command == "open" && control.size() == 7) {
      const auto size = integer(control, "bytes", 0, inputCeiling);
      const Limits limits{
          .inputBytes = inputCeiling,
          .sourcePixels = integer(control, "pixels", 1, gifPixelCeiling),
          .sourceExtent = static_cast<int>(integer(control, "extent", 1, gifExtentCeiling)),
          .decodedBytes = integer(control, "decoded", 1, byteCeiling),
          .metadataBytes = 0,
          .tiffMetadataBytes = 0,
          .metadataRecords = 0,
      };
      reply = session.load(read(input, size), limits);
    } else if (sequence != 0 && control.size() == 3 && command == "frame") {
      reply = session.next();
    } else if (sequence != 0 && control.size() == 3 && command == "restart") {
      reply = session.restart();
    } else {
      throw ProtocolError("invalid GIF request");
    }
    const auto& canvas = session.canvas();
    const auto bytes = reply["outcome"] == "frame" ? canvas.sizeInBytes() : 0;
    reply["gifProtocol"] = 1;
    reply["sequence"] = sequence;
    reply["bytes"] = bytes;
    const auto header = frame(reply);
    // QFile writes the raw bytes of the already validated RGBA scanlines.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto* pixels = reinterpret_cast<const char*>(canvas.constBits());
    if (output.write(header) != header.size() || (bytes != 0 && output.write(pixels, bytes) != bytes) ||
        !output.flush()) {
      return 73;
    }
  }
  return 78;
}
}  // namespace HolonightImages::Isolation
