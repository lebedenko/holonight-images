#pragma once
#include <QIODevice>

#include <holonight_images/image.h>
namespace HolonightImages {
// A device-only view prevents codecs from recovering/reopening a QFile pathname.
// Record read failures even when a plugin reports them as invalid image data.
class Device final : public QIODevice {
 public:
  Device(QIODevice& source, qint64 limit) : source_(source), limit_(limit) { open(ReadOnly | Unbuffered); }
  [[nodiscard]] bool limited() const { return limited_; }
  void restrictTo(qint64 limit) { limit_ = qMin(limit_, limit); }
  [[nodiscard]] qint64 remaining() const { return limit_ - pos(); }
  [[nodiscard]] bool failed() const { return failed_; }
  [[nodiscard]] qint64 size() const override { return qMin(source_.size(), limit_); }
  [[nodiscard]] bool isSequential() const override { return false; }
  bool seek(qint64 offset) override {
    if (offset > limit_) {
      limited_ = true;
      return false;
    }
    if (!source_.seek(offset)) {
      failed_ = true;
      return false;
    }
    return QIODevice::seek(offset);
  }

 protected:
  qint64 readData(char* data, qint64 size) override {
    const auto available = limit_ - source_.pos();
    if (available <= 0 || size == 0) {
      return 0;
    }
    const auto count = source_.read(data, qMin(size, available));
    if (count < 0) {
      failed_ = true;
    } else if (count == available) {
      // Keep the probe outside the codec's buffer, including during peek().
      char extra = 0;
      const auto probe = source_.read(&extra, 1);
      limited_ |= probe > 0;
      failed_ |= probe < 0;
    }
    return count;
  }
  qint64 writeData(const char* /*data*/, qint64 /*len*/) override { return -1; }

 private:
  QIODevice& source_;
  qint64 limit_;
  bool limited_ = false;
  bool failed_ = false;
};
inline bool valid(const Limits& limits) {
  return limits.inputBytes > 0 && limits.sourcePixels > 0 && limits.sourceExtent > 0 && limits.decodedBytes > 0 &&
         limits.metadataBytes > 0 && limits.tiffMetadataBytes > 0 && limits.metadataRecords > 0;
}
}  // namespace HolonightImages
