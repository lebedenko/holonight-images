// SPDX-License-Identifier: GPL-3.0-or-later
#include "gif-facts.h"

#include <QCoreApplication>
#include <QImage>
#include <QJsonDocument>
#include <QRect>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <gif_lib.h>
#include <memory>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
constexpr qsizetype InputLimit = 256LL * 1024 * 1024;
constexpr qint64 PixelLimit = 64'000'000;
constexpr GraphicsControlBlock DefaultControl{0, false, 0, NO_TRANSPARENT_COLOR};
constexpr quint32 Transparent = 0;

quint32 rgba(const GifColorType& color) {
  return qToBigEndian((quint32(color.Red) << 24) | (quint32(color.Green) << 16) | (quint32(color.Blue) << 8) | 255U);
}

void closeGif(GifFileType* gif) { DGifCloseFile(gif, nullptr); }

class Session {
 public:
  explicit Session(bool pauseInRead) : pauseInRead_(pauseInRead) {}

  QJsonObject load(QByteArray bytes) {
    bytes_ = std::move(bytes);
    loop_ = gifLoopFact(bytes_);
    return restart();
  }

  QJsonObject restart() {
    decoder_.reset();
    offset_ = 0;
    canvas_ = {};
    saved_ = {};
    previous_ = {};
    control_ = DefaultControl;
    std::vector<GifPixelType>().swap(row_);
    state_ = State::Error;
    if (loop_["scan_status"] != "complete") return {{"outcome", "error"}, {"intrinsic_loop", loop_}};
    decoder_.reset(DGifOpen(this, read, nullptr));
    if (!decoder_ || decoder_->SWidth <= 0 || decoder_->SHeight <= 0 || decoder_->SWidth > 32768 ||
        decoder_->SHeight > 32768 || qint64(decoder_->SWidth) * decoder_->SHeight > PixelLimit)
      return error();
    state_ = State::Ready;
    return {{"outcome", "loaded"}, {"intrinsic_loop", loop_}};
  }

  QJsonObject next() {
    if (state_ == State::End) return {{"outcome", "end"}};
    if (state_ == State::Error) return {{"outcome", "error"}};
    auto control = DefaultControl;
    while (true) {
      GifRecordType record;
      if (DGifGetRecordType(decoder_.get(), &record) != GIF_OK) return error();
      switch (record) {
        case TERMINATE_RECORD_TYPE:
          if (canvas_.isNull()) return error();
          state_ = State::End;
          return {{"outcome", "end"}};
        case EXTENSION_RECORD_TYPE:
          if (!extension(control)) return error();
          break;
        case IMAGE_DESC_RECORD_TYPE:
          if (!frame(control)) return error();
          return {{"outcome", "success"},
                  {"delay_ms", control.DelayTime * 10},
                  {"giflib_saved_images", decoder_->SavedImages != nullptr}};
        default:
          return error();
      }
    }
  }

  const QImage& canvas() const { return canvas_; }

 private:
  enum class State { Error, Ready, End };

  static int read(GifFileType* gif, GifByteType* output, int requested) {
    auto& session = *static_cast<Session*>(gif->UserData);
    if (session.pauseInRead_ && session.readingRow_) {
      std::fputs("giflib-row-read\n", stderr);
      std::fflush(stderr);
      for (;;) pause();
    }
    const auto count = std::min<qsizetype>(requested, session.bytes_.size() - session.offset_);
    std::memcpy(output, session.bytes_.constData() + session.offset_, size_t(count));
    session.offset_ += count;
    return int(count);
  }

  QJsonObject error() {
    state_ = State::Error;
    return {{"outcome", "error"}};
  }

  bool extension(GraphicsControlBlock& control) {
    int label;
    GifByteType* block = nullptr;
    if (DGifGetExtension(decoder_.get(), &label, &block) != GIF_OK) return false;
    if (label == GRAPHICS_EXT_FUNC_CODE && (!block || DGifExtensionToGCB(block[0], block + 1, &control) != GIF_OK))
      return false;
    // Plain text is a rendering block and this raster experiment cannot composite it.
    if (label == PLAINTEXT_EXT_FUNC_CODE) return false;
    while (block)
      if (DGifGetExtensionNext(decoder_.get(), &block) != GIF_OK) return false;
    return true;
  }

  quint32 background(const GraphicsControlBlock& control) const {
    const auto* map = decoder_->SColorMap;
    const int index = decoder_->SBackGroundColor;
    if (control.TransparentColor != NO_TRANSPARENT_COLOR || !map || index >= map->ColorCount) return Transparent;
    return rgba(map->Colors[index]);
  }

  void dispose() {
    if (control_.DisposalMode == DISPOSE_BACKGROUND) {
      for (int y = previous_.top(); y <= previous_.bottom(); ++y) {
        auto* output = reinterpret_cast<quint32*>(canvas_.scanLine(y)) + previous_.left();
        std::fill_n(output, previous_.width(), background(control_));
      }
    } else if (control_.DisposalMode == DISPOSE_PREVIOUS) {
      for (int y = 0; y < previous_.height(); ++y)
        std::memcpy(canvas_.scanLine(previous_.y() + y) + previous_.x() * 4, saved_.constScanLine(y),
                    size_t(saved_.bytesPerLine()));
    }
    saved_ = {};
  }

  bool frame(const GraphicsControlBlock& control) {
    // GetImageHeader leaves SavedImages empty. GetImageDesc appends per-frame metadata.
    if (DGifGetImageHeader(decoder_.get()) != GIF_OK) return false;
    const auto& image = decoder_->Image;
    if (image.Width <= 0 || image.Height <= 0 || image.Left + image.Width > decoder_->SWidth ||
        image.Top + image.Height > decoder_->SHeight)
      return false;
    const auto* map = image.ColorMap ? image.ColorMap : decoder_->SColorMap;
    if (!map || control.TransparentColor >= map->ColorCount) return false;
    if (canvas_.isNull()) {
      canvas_ = QImage(decoder_->SWidth, decoder_->SHeight, QImage::Format_RGBA8888_Premultiplied);
      if (canvas_.isNull()) return false;
      canvas_.fill(background(control));
    } else {
      dispose();
    }
    previous_ = QRect(image.Left, image.Top, image.Width, image.Height);
    control_ = control;
    if (control.DisposalMode == DISPOSE_PREVIOUS) {
      saved_ = canvas_.copy(previous_);
      if (saved_.isNull()) return false;
    }
    row_.resize(size_t(image.Width));
    auto drawRow = [&](int y) {
      readingRow_ = true;
      const auto status = DGifGetLine(decoder_.get(), row_.data(), image.Width);
      readingRow_ = false;
      if (status != GIF_OK) return false;
      auto* output = reinterpret_cast<quint32*>(canvas_.scanLine(image.Top + y)) + image.Left;
      for (int x = 0; x < image.Width; ++x) {
        const auto index = row_[size_t(x)];
        if (index >= map->ColorCount) return false;
        if (index != control.TransparentColor) output[x] = rgba(map->Colors[index]);
      }
      return true;
    };
    if (image.Interlace) {
      constexpr std::array offsets{0, 4, 2, 1};
      constexpr std::array steps{8, 8, 4, 2};
      for (size_t pass = 0; pass < offsets.size(); ++pass)
        for (int y = offsets[pass]; y < image.Height; y += steps[pass])
          if (!drawRow(y)) return false;
    } else {
      for (int y = 0; y < image.Height; ++y)
        if (!drawRow(y)) return false;
    }
    return true;
  }

  QByteArray bytes_;
  QJsonObject loop_;
  qsizetype offset_ = 0;
  std::unique_ptr<GifFileType, decltype(&closeGif)> decoder_{nullptr, closeGif};
  QImage canvas_;
  QImage saved_;
  QRect previous_;
  GraphicsControlBlock control_ = DefaultControl;
  std::vector<GifPixelType> row_;
  State state_ = State::Error;
  bool pauseInRead_ = false;
  bool readingRow_ = false;
};
}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  Session session(app.arguments().contains("--pause-in-read"));
  for (;;) {
    quint32 length;
    if (std::fread(&length, 1, 4, stdin) != 4) return 2;
    length = qFromBigEndian(length);
    if (!length || length > 65536) return 2;
    QByteArray json(length, Qt::Uninitialized);
    if (std::fread(json.data(), 1, length, stdin) != length) return 2;
    const auto request = QJsonDocument::fromJson(json).object();
    const auto size = request.value("bytes").toInteger(-1);
    if (size < 0 || size > InputLimit) return 2;
    QByteArray bytes(size, Qt::Uninitialized);
    if (std::fread(bytes.data(), 1, size_t(size), stdin) != size_t(size)) return 2;
    const auto op = request.value("op").toString();
    QJsonObject response{{"outcome", "unsupported"}};
    if (op == "load") response = session.load(std::move(bytes));
    if (op == "restart") response = session.restart();
    if (op == "frame") response = session.next();
    if (op == "close") response = {{"outcome", "closed"}};
    const bool frame = op == "frame" && response["outcome"] == "success";
    const auto& image = session.canvas();
    response["bytes"] = frame ? image.sizeInBytes() : 0;
    response["width"] = frame ? image.width() : 0;
    response["height"] = frame ? image.height() : 0;
    response["stride"] = frame ? image.bytesPerLine() : 0;
    json = QJsonDocument(response).toJson(QJsonDocument::Compact);
    length = qToBigEndian(quint32(json.size()));
    if (std::fwrite(&length, 1, 4, stdout) != 4 ||
        std::fwrite(json.data(), 1, size_t(json.size()), stdout) != size_t(json.size()))
      return 2;
    if (frame && std::fwrite(image.constBits(), 1, size_t(image.sizeInBytes()), stdout) != size_t(image.sizeInBytes()))
      return 2;
    if (std::fflush(stdout) != 0) return 2;
    if (op == "close") return 0;
  }
}
