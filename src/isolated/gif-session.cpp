// SPDX-License-Identifier: GPL-3.0-or-later
#include "capture.h"
#include "runtime.h"

#include <QThread>

namespace HolonightImages {
namespace {
template <typename T>
IsolatedResult<T> gifResult(const Isolation::TransportResult& transport, std::optional<T> result = {}) {
  return {
      .runtime = transport.status,
      .result = std::move(result),
      .diagnostic = transport.diagnostic,
      .elapsedMilliseconds = transport.elapsed,
      .peakMemoryBytes = transport.peak_memory,
      .startupMilliseconds = transport.startup,
      .operationMilliseconds = transport.operation,
  };
}
}  // namespace

class GifSession::State {
 public:
  explicit State(GenerationLease lease) : generation(std::move(lease)) {}

  void requireThread() const {
    if (QThread::currentThread() != thread) {
      qFatal("GifSession must be used and destroyed on its construction thread");
    }
  }

  template <typename T>
  IsolatedResult<T> command(Isolation::GifCommand command, const QByteArray& bytes, const std::atomic_bool& cancelled,
                            T Isolation::GifReply::* field) {
    if (!execution) {
      return gifResult<T>({.status = RuntimeStatus::Unavailable, .reply = {}, .diagnostic = "GIF session is closed"});
    }
    std::optional<Isolation::GifReply> reply;
    const auto transport = execution->gifCommand(command, bytes, limits, info, cancelled, reply);
    return gifResult<T>(transport, reply ? std::optional<T>(std::move((*reply).*field)) : std::nullopt);
  }

  GenerationLease generation;
  QThread* thread = QThread::currentThread();
  std::optional<Isolation::Execution> execution;
  std::optional<SessionLifecycleResult> cleanup_failure;
  Limits limits{};
  GifInfo info;
};

GifSession::GifSession(GenerationLease generation) : state_(std::make_unique<State>(std::move(generation))) {}
GifSession::~GifSession() { state_->requireThread(); }

IsolatedResult<GifInfo> GifSession::open(QIODevice& source, const Limits& limits, const std::atomic_bool& cancelled) {
  const auto closed = close();
  if (closed.runtime == RuntimeStatus::CleanupFailure) {
    return gifResult<GifInfo>({.status = closed.runtime, .reply = {}, .diagnostic = closed.diagnostic});
  }
  if (!state_->generation.supportsGifSessions()) {
    return gifResult<GifInfo>({.reply = {}, .diagnostic = "generation does not support GIF sessions"});
  }
  if (limits.inputBytes <= 0 || limits.sourcePixels <= 0 || limits.sourceExtent <= 0 || limits.decodedBytes <= 0) {
    return gifResult<GifInfo>({.status = RuntimeStatus::Success, .reply = {}, .diagnostic = {}},
                              GifInfo{.outcome = Outcome::ResourceLimit, .canvas = {}, .loopDeclaration = {}});
  }
  auto capture = Isolation::capture(source, qMin(limits.inputBytes, Isolation::inputCeiling), cancelled);
  if (capture.outcome == Isolation::CaptureOutcome::Cancelled) {
    return gifResult<GifInfo>({.status = RuntimeStatus::Cancelled, .reply = {}, .diagnostic = "cancelled"});
  }
  if (capture.outcome != Isolation::CaptureOutcome::Success) {
    const auto outcome =
        capture.outcome == Isolation::CaptureOutcome::IoFailure ? Outcome::IoFailure : Outcome::ResourceLimit;
    return gifResult<GifInfo>({.status = RuntimeStatus::Success, .reply = {}, .diagnostic = {}},
                              GifInfo{.outcome = outcome, .canvas = {}, .loopDeclaration = {}});
  }
  state_->execution.emplace(state_->generation.runtimeDirectory(), state_->generation);
  const auto prepared = state_->execution->prepare(cancelled, false, true);
  if (prepared.status != RuntimeStatus::Success) {
    return gifResult<GifInfo>(prepared);
  }
  state_->limits = limits;
  auto result = state_->command(Isolation::GifCommand::Open, capture.bytes, cancelled, &Isolation::GifReply::info);
  if (result.result) {
    state_->info = *result.result;
  }
  return result;
}

IsolatedResult<GifFrame> GifSession::nextFrame(const std::atomic_bool& cancelled) {
  state_->requireThread();
  return state_->command(Isolation::GifCommand::Frame, {}, cancelled, &Isolation::GifReply::frame);
}

IsolatedResult<GifInfo> GifSession::restart(const std::atomic_bool& cancelled) {
  state_->requireThread();
  return state_->command(Isolation::GifCommand::Restart, {}, cancelled, &Isolation::GifReply::info);
}

SessionLifecycleResult GifSession::close() {
  state_->requireThread();
  if (state_->cleanup_failure) {
    return *state_->cleanup_failure;
  }
  if (!state_->execution) {
    return {.runtime = RuntimeStatus::Success, .diagnostic = {}, .startupMilliseconds = 0};
  }
  const auto transport = state_->execution->retire();
  state_->execution.reset();
  state_->info = {};
  if (transport.status == RuntimeStatus::CleanupFailure) {
    state_->cleanup_failure = SessionLifecycleResult{
        .runtime = transport.status,
        .diagnostic = transport.diagnostic,
        .startupMilliseconds = transport.startup,
    };
    return *state_->cleanup_failure;
  }
  return {.runtime = RuntimeStatus::Success, .diagnostic = {}, .startupMilliseconds = transport.startup};
}
}  // namespace HolonightImages
