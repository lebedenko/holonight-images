// SPDX-License-Identifier: GPL-3.0-or-later
#include "../device.h"
#include "../linked-names.h"
#include "capture.h"
#include "runtime.h"

#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QScopeGuard>

#include <type_traits>

namespace HolonightImages {
namespace {
Q_LOGGING_CATEGORY(svgPhases, "holonight.svg.grid.phases", QtWarningMsg)
template <typename T, typename Select>
IsolatedResult<T> run(const QString& runtime, QIODevice& source, const Isolation::Request& request,
                      const std::atomic_bool& cancelled, Select select,
                      const Isolation::TransactionCoordinator& coordinate = {}, const GenerationLease& generation = {},
                      Isolation::Execution* session = nullptr, bool* completed = nullptr,
                      const Isolation::SvgCoordinator& coordinateSvg = {}) {
  QElapsedTimer clock;
  clock.start();
  IsolatedResult<T> result;
  const auto& limits = request.options.limits;
  auto local = [&](Outcome outcome) {
    T value;
    if constexpr (std::is_same_v<T, SvgRenderResult>) {
      value.inspection.outcome = outcome;
    } else {
      value.outcome = outcome;
    }
    result.runtime = RuntimeStatus::Success;
    result.result = std::move(value);
    result.elapsedMilliseconds = clock.elapsed();
    return result;
  };
  if (cancelled.load()) {
    result.runtime = RuntimeStatus::Cancelled;
    return result;
  }
  if constexpr (std::is_same_v<T, SvgRenderResult> || std::is_same_v<T, SvgResourceDiscovery>) {
    if (((request.operation == Isolation::Operation::Svg || request.operation == Isolation::Operation::LinkedSvg) &&
         request.options.bound.isEmpty()) ||
        limits.inputBytes <= 0 || limits.inputBytes > Isolation::svgInputCeiling || limits.decodedBytes <= 0 ||
        limits.decodedBytes > Isolation::byteCeiling ||
        (Isolation::isViewport(request.operation) && !Isolation::validViewport(request))) {
      return local(Outcome::ResourceLimit);
    }
  } else if (!valid(limits) || limits.inputBytes > Isolation::byteCeiling ||
             limits.decodedBytes > Isolation::byteCeiling || limits.metadataBytes > Isolation::byteCeiling ||
             limits.tiffMetadataBytes > Isolation::byteCeiling || limits.sourcePixels > INT_MAX) {
    return local(Outcome::ResourceLimit);
  }
  if (request.options.orientation != OrientationPolicy::Apply &&
      request.options.orientation != OrientationPolicy::Ignore) {
    return local(Outcome::Unsupported);
  }
  auto captured = Isolation::capture(source, limits.inputBytes, cancelled);
  if constexpr (std::is_same_v<T, SvgRenderResult>) {
    qCDebug(svgPhases) << "source-capture-ns" << clock.nsecsElapsed();
  }
  if (captured.outcome == Isolation::CaptureOutcome::Cancelled) {
    result.runtime = RuntimeStatus::Cancelled;
    return result;
  }
  if (captured.outcome == Isolation::CaptureOutcome::IoFailure) {
    return local(Outcome::IoFailure);
  }
  if (captured.outcome == Isolation::CaptureOutcome::ResourceLimit) {
    return local(Outcome::ResourceLimit);
  }
  if (Isolation::isLinked(request.operation)) {
    if (request.resources.size() > 256) return local(Outcome::ResourceLimit);
    for (auto it = request.resources.keyBegin(); it != request.resources.keyEnd(); ++it) {
      if (it->size() > 1024 || it->toUtf8().size() > 1024) return local(Outcome::ResourceLimit);
    }
    if (!validLinkedNames(request.resources.keys())) {
      auto rejected = local(Outcome::Unsupported);
      if constexpr (std::is_same_v<T, SvgRenderResult>)
        rejected.result->inspection.resourceReason = SvgResourceReason::ExternalReference;
      return rejected;
    }
    qint64 remaining = Isolation::byteCeiling - captured.bytes.size();
    for (const auto& resource : request.resources) {
      if (resource.size() > remaining) return local(Outcome::ResourceLimit);
      remaining -= resource.size();
    }
    try {
      Isolation::frame(Isolation::requestControl(request, captured.bytes.size()));
    } catch (const Isolation::ProtocolError&) {
      return local(Outcome::ResourceLimit);
    }
  }
  auto wireRequest = request;
  if (wireRequest.options.bound.isEmpty()) {
    wireRequest.options.bound = {};
  }
  auto transport = session ? session->transaction(wireRequest, captured.bytes, cancelled, coordinate)
                           : Isolation::dispatch(runtime, wireRequest, captured.bytes, cancelled, coordinate,
                                                 generation, coordinateSvg);
  if (completed) {
    *completed = session && transport.status == RuntimeStatus::Success && transport.reply.has_value();
  }
  result.runtime = transport.status;
  result.diagnostic = transport.diagnostic;
  result.elapsedMilliseconds = clock.elapsed();
  result.peakMemoryBytes = transport.peak_memory;
  result.startupMilliseconds = transport.startup;
  result.operationMilliseconds = transport.operation;
  if (transport.reply) {
    result.result = select(std::move(*transport.reply));
  }
  return result;
}
}  // namespace
struct TransactionAccess {
  static Isolation::TransactionCoordinator make(const std::atomic_bool& cancelled,
                                                const SourceCoordinator& coordinate) {
    return [&cancelled, coordinate](const Inspection& inspection, const Isolation::TransactionExchange& exchange) {
      return withTransaction(cancelled, exchange,
                             [&](SourceTransaction& transaction) { return coordinate(inspection, transaction); });
    };
  }

  template <typename Coordinate>
  static auto withTransaction(const std::atomic_bool& cancelled, const Isolation::TransactionExchange& exchange,
                              Coordinate coordinate) -> std::invoke_result_t<Coordinate, SourceTransaction&> {
    std::exception_ptr failure;
    SourceTransaction transaction([&](QIODevice* candidate, const DecodeOptions& options) {
      try {
        if (failure) {
          std::rethrow_exception(failure);
        }
        const Isolation::Request request{
            .operation = Isolation::Operation::Decode,
            .options = options,
            .metadata = true,
        };
        // Round-trip controls before sending to validate caller-supplied limits.
        qint64 count = 0;
        Isolation::parseRequest(Isolation::requestControl(request, 0), count);
        QByteArray bytes;
        if (candidate) {
          auto captured = Isolation::capture(*candidate, options.limits.inputBytes, cancelled);
          if (captured.outcome != Isolation::CaptureOutcome::Success) {
            if (captured.outcome == Isolation::CaptureOutcome::Cancelled) {
              throw Isolation::ProtocolError("cancelled during candidate capture");
            }
            DecodeResult failed;
            failed.outcome =
                captured.outcome == Isolation::CaptureOutcome::IoFailure ? Outcome::IoFailure : Outcome::ResourceLimit;
            return failed;
          }
          bytes = std::move(captured.bytes);
        }
        return exchange(request, bytes, candidate == nullptr).decoded;
      } catch (...) {
        failure = std::current_exception();
        throw;
      }
    });
    auto selected = coordinate(transaction);
    if (failure) {
      std::rethrow_exception(failure);
    }
    return selected;
  }
};
IsolatedClient::IsolatedClient(QString runtimeDirectory) : runtimeDirectory_(std::move(runtimeDirectory)) {}
IsolatedClient::IsolatedClient(GenerationLease generation)
    : runtimeDirectory_(generation.runtimeDirectory()), generation_(std::move(generation)) {}
IsolatedResult<Inspection> IsolatedClient::inspect(QIODevice& source, const Limits& limits,
                                                   const std::atomic_bool& cancelled, OrientationPolicy orientation,
                                                   bool metadata) const {
  return run<Inspection>(
      runtimeDirectory_, source,
      {
          .operation = Isolation::Operation::Inspect,
          .options = {.limits = limits, .bound = {}, .orientation = orientation},
          .metadata = metadata,
      },
      cancelled, [](Isolation::Reply reply) { return std::move(reply.inspection); }, {}, generation_);
}
IsolatedResult<MetadataResult> IsolatedClient::readMetadata(QIODevice& source, const Limits& limits,
                                                            const std::atomic_bool& cancelled) const {
  return run<MetadataResult>(
      runtimeDirectory_, source,
      {.operation = Isolation::Operation::Metadata, .options = {.limits = limits, .bound = {}}, .metadata = true},
      cancelled, [](Isolation::Reply reply) { return std::move(reply.metadata); }, {}, generation_);
}
IsolatedResult<DecodeResult> IsolatedClient::decode(QIODevice& source, const DecodeOptions& options,
                                                    const std::atomic_bool& cancelled) const {
  return run<DecodeResult>(
      runtimeDirectory_, source, {.operation = Isolation::Operation::Decode, .options = options, .metadata = true},
      cancelled, [](Isolation::Reply reply) { return std::move(reply.decoded); }, {}, generation_);
}
IsolatedResult<SvgRenderResult> IsolatedClient::rasterizeSvg(QIODevice& source, const IsolatedSvgRenderOptions& options,
                                                             const std::atomic_bool& cancelled) const {
  Limits limits{};
  limits.inputBytes = options.inputBytes;
  limits.decodedBytes = options.outputBytes;
  return run<SvgRenderResult>(
      runtimeDirectory_, source,
      {.operation = Isolation::Operation::Svg, .options = {.limits = limits, .bound = options.bound}}, cancelled,
      [](Isolation::Reply reply) { return std::move(reply.svg); }, {}, generation_);
}
IsolatedResult<SvgRenderResult> IsolatedClient::rasterizeSvgViewport(QIODevice& source,
                                                                     const IsolatedSvgRenderOptions& options,
                                                                     const QTransform& documentToDevice,
                                                                     const std::atomic_bool& cancelled) const {
  Limits limits{};
  limits.inputBytes = options.inputBytes;
  limits.decodedBytes = options.outputBytes;
  return run<SvgRenderResult>(
      runtimeDirectory_, source,
      {
          .operation = Isolation::Operation::SvgViewport,
          .options = {.limits = limits, .bound = options.bound},
          .document_to_device = documentToDevice,
      },
      cancelled, [](Isolation::Reply reply) { return std::move(reply.svg); }, {}, generation_);
}
IsolatedResult<SvgResourceDiscovery> IsolatedClient::discoverSvgResources(QIODevice& source,
                                                                          const std::atomic_bool& cancelled) const {
  Limits limits{};
  limits.inputBytes = Isolation::svgInputCeiling;
  limits.decodedBytes = Isolation::byteCeiling;
  return run<SvgResourceDiscovery>(
      runtimeDirectory_, source,
      {.operation = Isolation::Operation::SvgDiscover, .options = {.limits = limits, .bound = {}}}, cancelled,
      [](Isolation::Reply reply) { return std::move(reply.discovery); }, {}, generation_);
}
IsolatedResult<SvgRenderResult> IsolatedClient::rasterizeLinkedSvg(QIODevice& source, const SvgResources& resources,
                                                                   const IsolatedSvgRenderOptions& options,
                                                                   const std::atomic_bool& cancelled) const {
  Limits limits{};
  limits.inputBytes = options.inputBytes;
  limits.decodedBytes = options.outputBytes;
  return run<SvgRenderResult>(
      runtimeDirectory_, source,
      {.operation = Isolation::Operation::LinkedSvg,
       .options = {.limits = limits, .bound = options.bound},
       .resources = resources},
      cancelled, [](Isolation::Reply reply) { return std::move(reply.svg); }, {}, generation_);
}
IsolatedResult<SvgRenderResult> IsolatedClient::rasterizeLinkedSvgViewport(QIODevice& source,
                                                                           const SvgResources& resources,
                                                                           const IsolatedSvgRenderOptions& options,
                                                                           const QTransform& documentToDevice,
                                                                           const std::atomic_bool& cancelled) const {
  Limits limits{};
  limits.inputBytes = options.inputBytes;
  limits.decodedBytes = options.outputBytes;
  return run<SvgRenderResult>(
      runtimeDirectory_, source,
      {
          .operation = Isolation::Operation::LinkedViewport,
          .options = {.limits = limits, .bound = options.bound},
          .document_to_device = documentToDevice,
          .resources = resources,
      },
      cancelled, [](Isolation::Reply reply) { return std::move(reply.svg); }, {}, generation_);
}
IsolatedResult<SvgRenderResult> IsolatedClient::svgSourceTransaction(QIODevice& source, qint64 inputBytes,
                                                                     qint64 outputBytes,
                                                                     const std::atomic_bool& cancelled,
                                                                     const SvgSourceCoordinator& coordinate) const {
  return svgSourceTransaction(
      source, inputBytes, outputBytes, cancelled,
      [&](const SvgInspection& inspection, const SvgCacheDecoder&) { return coordinate(inspection); });
}
IsolatedResult<SvgRenderResult> IsolatedClient::svgSourceTransaction(QIODevice& source, qint64 inputBytes,
                                                                     qint64 outputBytes,
                                                                     const std::atomic_bool& cancelled,
                                                                     const SvgCacheCoordinator& coordinate) const {
  Limits limits{};
  limits.inputBytes = inputBytes;
  limits.decodedBytes = outputBytes;
  return run<SvgRenderResult>(
      runtimeDirectory_, source,
      {.operation = Isolation::Operation::SvgInspect, .options = {.limits = limits, .bound = {}}}, cancelled,
      [](Isolation::Reply reply) { return std::move(reply.svg); }, {}, generation_, nullptr, nullptr,
      [&](const SvgInspection& inspection, const Isolation::TransactionExchange& exchange) {
        if (!exchange) {
          return coordinate(inspection, {});
        }
        return TransactionAccess::withTransaction(cancelled, exchange, [&](SourceTransaction& transaction) {
          return coordinate(inspection, [&](QIODevice& candidate, const DecodeOptions& options) {
            return transaction.decodeCachedPng(candidate, options);
          });
        });
      });
}
DecodeResult SourceTransaction::decodeCachedPng(QIODevice& candidate, const DecodeOptions& options) {
  return exchange_(&candidate, options);
}
DecodeResult SourceTransaction::decodeSource(const DecodeOptions& options) { return exchange_(nullptr, options); }
IsolatedResult<DecodeResult> IsolatedClient::sourceTransaction(QIODevice& source, const Limits& limits,
                                                               const std::atomic_bool& cancelled,
                                                               const SourceCoordinator& coordinate) const {
  return run<DecodeResult>(
      runtimeDirectory_, source,
      {.operation = Isolation::Operation::Inspect, .options = {.limits = limits, .bound = {}}, .metadata = true},
      cancelled, [](Isolation::Reply reply) { return std::move(reply.decoded); },
      TransactionAccess::make(cancelled, coordinate), generation_);
}
class ReusableSession::State {
 public:
  bool busy = false;
  GenerationLease lease;
  std::function<void()> transaction_started;
  std::unique_ptr<Isolation::Execution> execution;
  explicit State(GenerationLease generation) : lease(std::move(generation)) {}
};
ReusableSession::ReusableSession(GenerationLease generation) : state_(std::make_unique<State>(std::move(generation))) {}
ReusableSession::~ReusableSession() = default;
ReusableSession::ReusableSession(ReusableSession&&) noexcept = default;
ReusableSession& ReusableSession::operator=(ReusableSession&&) noexcept = default;
void ReusableSession::setTransactionStartedCallback(std::function<void()> callback) {
  if (state_->busy) {
    return;
  }
  state_->transaction_started = std::move(callback);
  if (state_->execution) {
    state_->execution->setTransactionStartedCallback(state_->transaction_started);
  }
}
SessionLifecycleResult ReusableSession::prepare(const std::atomic_bool& cancelled) {
  if (state_->execution) {
    return {.runtime = RuntimeStatus::Unavailable, .diagnostic = "session already prepared"};
  }
  state_->execution = std::make_unique<Isolation::Execution>(state_->lease.runtimeDirectory(), state_->lease);
  state_->execution->setTransactionStartedCallback(state_->transaction_started);
  const auto result = state_->execution->prepare(cancelled, true);
  return {.runtime = result.status, .diagnostic = result.diagnostic, .startupMilliseconds = result.startup};
}
bool ReusableSession::ready() const {
  return state_ && !state_->busy && state_->execution && state_->execution->ready();
}
qint64 ReusableSession::idleMemoryBytes() const { return ready() ? state_->execution->idleMemory() : -1; }
SessionLifecycleResult ReusableSession::retire() {
  if (!state_ || !state_->execution) {
    return {.runtime = RuntimeStatus::Success, .diagnostic = {}};
  }
  if (state_->busy) {
    return {.runtime = RuntimeStatus::Unavailable, .diagnostic = "session is busy"};
  }
  const auto result = state_->execution->retire();
  return {
      .runtime =
          result.status == RuntimeStatus::CleanupFailure ? RuntimeStatus::CleanupFailure : RuntimeStatus::Success,
      .diagnostic = result.diagnostic,
      .startupMilliseconds = result.startup,
  };
}
SessionResult<DecodeResult> ReusableSession::sourceTransaction(QIODevice& source, const Limits& limits,
                                                               const std::atomic_bool& cancelled,
                                                               const SourceCoordinator& coordinate) {
  if (!ready()) {
    return {.runtime = RuntimeStatus::Unavailable, .result = {}, .diagnostic = "session is not ready"};
  }
  state_->busy = true;
  const auto reset = qScopeGuard([this] { state_->busy = false; });
  bool completed = false;
  auto result = run<DecodeResult>(
      {}, source,
      {.operation = Isolation::Operation::Inspect, .options = {.limits = limits, .bound = {}}, .metadata = true},
      cancelled, [](Isolation::Reply reply) { return std::move(reply.decoded); },
      TransactionAccess::make(cancelled, coordinate), state_->lease, state_->execution.get(), &completed);
  return {
      .completionAcknowledged = completed,
      .runtime = result.runtime,
      .result = std::move(result.result),
      .diagnostic = result.diagnostic,
      .elapsedMilliseconds = result.elapsedMilliseconds,
      .peakMemoryBytes = result.peakMemoryBytes,
      .operationMilliseconds = result.operationMilliseconds,
  };
}
}  // namespace HolonightImages
