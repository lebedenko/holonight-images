// SPDX-License-Identifier: GPL-3.0-or-later
#include <QBuffer>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <chrono>
#include <holonight_images/isolated.h>
#include <stdexcept>
#include <thread>

using namespace HolonightImages;
namespace {
constexpr Limits limits{
    .inputBytes = 1024,
    .sourcePixels = 64,
    .sourceExtent = 8,
    .decodedBytes = 256,
    .metadataBytes = 0,
    .tiffMetadataBytes = 0,
    .metadataRecords = 0,
};
const std::atomic_bool running{false};

void require(bool accepted, const QString& message) {
  if (!accepted) {
    throw std::runtime_error(message.toStdString());
  }
}
QByteArray read(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
QSet<QString> scopes() {
  QSet<QString> groups;
  QDirIterator entries("/sys/fs/cgroup", {"holonight-images-*.scope"}, QDir::Dirs, QDirIterator::Subdirectories);
  while (entries.hasNext()) {
    groups.insert(entries.next());
  }
  return groups;
}
bool stopped(const QString& scope) {
  for (const auto& pid : read(scope + "/cgroup.procs").simplified().split(' ')) {
    for (const auto& line : read("/proc/" + QString::fromLatin1(pid) + "/status").split('\n')) {
      if (line.startsWith("State:") && line.contains("T (stopped)")) {
        return true;
      }
    }
  }
  return false;
}
void checkCancellation(const QString& managed, QBuffer& source) {
  RuntimeOwner owner(managed);
  GifSession session(owner.acquire());
  const auto before = scopes();
  const auto opened = session.open(source, limits, running);
  require(opened.result && opened.result->outcome == Outcome::Success, "pause helper open: " + opened.diagnostic);
  const auto added = scopes() - before;
  require(added.size() == 1, "expected one new GIF worker scope");
  const auto scope = *added.begin();
  std::atomic_bool cancelled{false};
  bool active = false;
  std::jthread observer([&] {
    const QDeadlineTimer deadline(5000);
    while (!deadline.hasExpired() && !stopped(scope)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    active = stopped(scope);
    cancelled.store(true);
  });
  const auto frame = session.nextFrame(cancelled);
  observer.join();
  require(active, "worker never stopped inside the GIFLIB scanline read callback");
  require(frame.runtime == RuntimeStatus::Cancelled && !frame.result, "active GIF cancellation: " + frame.diagnostic);
  require(!QFileInfo::exists(scope) || read(scope + "/cgroup.events").split('\n').contains("populated 0"),
          "GIF cancellation left a populated scope");
  require(session.close().runtime == RuntimeStatus::Success && !owner.launchesDisabled(), "GIF cancellation cleanup");
}
}  // namespace

void verifyGifInventory(const QString& runtime) {
  const auto manifest = QJsonDocument::fromJson(read(runtime + "/manifest.json")).object();
  require(manifest["gifProtocol"].toInt() == 1, "staged GIF capability missing");
  for (const auto& entry : manifest["files"].toArray()) {
    const auto path = entry.toObject()["path"].toString();
    if (QFileInfo(path).fileName().startsWith("libgif.so.")) {
      const auto data = read(runtime + "/" + path);
      require(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() ==
                  entry.toObject()["sha256"].toString().toLatin1(),
              "staged GIFLIB inventory digest mismatch");
      return;
    }
  }
  throw std::runtime_error("GIFLIB absent from relocated runtime manifest");
}

void checkGifSession(const QString& runtime, const QString& fixtures, const QString& managedRoot) {
  RuntimeOwner owner(managedRoot + "/production");
  const auto lease = owner.acquire();
  require(lease.supportsGifSessions(), owner.diagnostic());
  require(read(runtime + "/manifest.json") == read(lease.runtimeDirectory() + "/manifest.json"),
          "protected generation must match the relocated runtime");
  QBuffer source;
  const auto original = read(fixtures + "/sample.gif");
  source.setData(original);
  require(source.open(QIODevice::ReadOnly), "GIF fixture");
  GifSession session(lease);
  const auto opened = session.open(source, limits, running);
  require(opened.result && opened.result->outcome == Outcome::Success, "GIF open: " + opened.diagnostic);
  require(opened.result->canvas == QSize(1, 1) && opened.result->loopDeclaration == 0, "GIF intrinsic facts");
  source.close();
  source.setData("device no longer holds the GIF");
  auto expectFrame = [&](QColor color, int delay) {
    const auto frame = session.nextFrame(running);
    require(frame.result && frame.result->status == GifFrameStatus::Frame, "GIF frame: " + frame.diagnostic);
    require(frame.result->image.format() == QImage::Format_RGBA8888_Premultiplied &&
                frame.result->image.pixelColor(0, 0) == color && frame.result->delayMilliseconds == delay,
            "GIF pixel or raw delay mismatch");
  };
  expectFrame(Qt::red, 100);
  require(session.restart(running).result.has_value(), "GIF restart before exhaustion");
  expectFrame(Qt::red, 100);
  expectFrame(Qt::green, 200);
  for (int attempt = 0; attempt < 2; ++attempt) {
    const auto end = session.nextFrame(running);
    require(end.result && end.result->status == GifFrameStatus::End && end.result->image.isNull(), "stable GIF end");
  }
  require(session.restart(running).result.has_value(), "GIF restart after exhaustion");
  expectFrame(Qt::red, 100);
  require(session.close().runtime == RuntimeStatus::Success, "GIF close");
  source.setData(original.chopped(1));
  require(source.open(QIODevice::ReadOnly), "malformed GIF fixture");
  const auto damaged = session.open(source, limits, running);
  require(damaged.runtime == RuntimeStatus::Success && damaged.result && damaged.result->outcome == Outcome::Damaged,
          "GIF damage status");
  source.close();
  source.setData(original);
  require(source.open(QIODevice::ReadOnly), "GIF fixture reopen");
  auto bounded = limits;
  bounded.decodedBytes = 3;
  const auto limited = session.open(source, bounded, running);
  require(limited.result && limited.result->outcome == Outcome::ResourceLimit, "GIF decoded bytes limit");

  RuntimeOwner legacy(managedRoot + "/legacy");
  const auto old = legacy.acquire();
  require(old && !old.supportsGifSessions() && old.supportsSessions(), legacy.diagnostic());
  GifSession unsupported(old);
  const auto unavailable = unsupported.open(source, limits, running);
  require(unavailable.runtime == RuntimeStatus::Unavailable && !unavailable.result, "legacy GIF availability");
  auto options = DecodeOptions{.limits = limits, .bound = {}};
  options.limits.metadataBytes = 1024;
  options.limits.tiffMetadataBytes = 1024;
  options.limits.metadataRecords = 32;
  const auto raster = IsolatedClient(old).decode(source, options, running);
  require(raster.result && raster.result->outcome == Outcome::Success, "legacy raster: " + raster.diagnostic);
  ReusableSession reusable(old);
  const auto prepared = reusable.prepare(running);
  require(prepared.runtime == RuntimeStatus::Success, "legacy reusable preparation: " + prepared.diagnostic);
  const auto decoded = reusable.sourceTransaction(
      source, options.limits, running,
      [&](const Inspection&, SourceTransaction& transaction) { return transaction.decodeSource(options); });
  require(decoded && decoded.result->outcome == Outcome::Success, "legacy reusable raster: " + decoded.diagnostic);
  require(reusable.retire().runtime == RuntimeStatus::Success, "legacy reusable cleanup");

  checkCancellation(managedRoot + "/pause", source);

  QFile finite(fixtures + "/transparent.gif");
  require(finite.open(QIODevice::ReadOnly), "finite-loop GIF fixture");
  const auto repeats = session.open(finite, limits, running);
  require(repeats.result && repeats.result->loopDeclaration == 2, "GIF finite raw loop declaration");
  QFile undeclared(fixtures + "/gif87a.gif");
  require(undeclared.open(QIODevice::ReadOnly), "undeclared-loop GIF fixture");
  const auto noLoop = session.open(undeclared, limits, running);
  require(noLoop.result && noLoop.result->outcome == Outcome::Success && !noLoop.result->loopDeclaration,
          "GIF absent loop declaration");
  expectFrame(Qt::red, 0);
  require(session.close().runtime == RuntimeStatus::Success, "GIF final cleanup");
}
