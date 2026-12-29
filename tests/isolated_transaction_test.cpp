// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/isolated/protocol.h"
#include "../src/isolated/runtime.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QProcess>
#include <QtEndian>

#include <gtest/gtest.h>
using namespace HolonightImages;
using namespace HolonightImages::Isolation;
namespace {
const Limits limits{
    .inputBytes = 1048576,
    .sourcePixels = 100000,
    .sourceExtent = 1000,
    .decodedBytes = 1048576,
    .metadataBytes = 1024,
    .tiffMetadataBytes = 1024,
    .metadataRecords = 100,
};
QByteArray png(QColor color) {
  QImage image(30, 20, QImage::Format_ARGB32);
  image.fill(color);
  QByteArray bytes;
  QBuffer buffer(&bytes);
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, "PNG");
  return bytes;
}
class TransactionHelper : public testing::Test {
 protected:
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes)
  QProcess process;
  QByteArray receive(qint64 count) {
    QByteArray bytes;
    while (bytes.size() < count) {
      bytes += process.read(count - bytes.size());
      if (bytes.size() < count && !process.waitForReadyRead(1000)) {
        throw ProtocolError("test helper EOF");
      }
    }
    return bytes;
  }
  void SetUp() override {
    process.start(QString::fromLocal8Bit(HELPER_PATH), {});
    ASSERT_TRUE(process.waitForStarted());
    ASSERT_EQ(receive(1), "R");
  }
  void TearDown() override {
    if (process.state() != QProcess::NotRunning) {
      process.kill();
      process.waitForFinished();
    }
  }
  void send(int sequence, bool retained, const Request& request, const QByteArray& bytes) {
    auto record = requestControl(request, bytes.size());
    record["transactionVersion"] = 1;
    record["sequence"] = sequence;
    record["retainedSource"] = retained;
    process.write(frame(record) + bytes);
    process.waitForBytesWritten();
  }
  Reply reply(int sequence, const Request& request) {
    const auto length = qFromBigEndian<quint32>(receive(4).constData());
    auto record = parseControl(receive(length));
    integer(record, "transactionVersion", 1, 1);
    integer(record, "sequence", sequence, sequence);
    return parseReply(record, receive(integer(record, "bytes", 0, limits.decodedBytes)), request);
  }
  void finish() {
    process.write("A");
    process.closeWriteChannel();
    ASSERT_TRUE(process.waitForFinished());
    ASSERT_EQ(process.exitCode(), 0);
    ASSERT_TRUE(process.readAllStandardOutput().isEmpty());
  }
};
class SvgHelper : public TransactionHelper {
 protected:
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes)
  const Request inspect{.operation = Operation::SvgInspect, .options = {.limits = limits, .bound = {}}};
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes)
  const Request candidate{.operation = Operation::Decode, .options = {.limits = limits, .bound = {30, 20}}};
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes)
  const Request render{.operation = Operation::SvgRender, .options = {.limits = limits, .bound = {128, 128}}};
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes)
  const QByteArray document =
      "<svg xmlns='http://www.w3.org/2000/svg' width='7.5' height='3.5'><rect width='8' height='4' fill='red'/></svg>";

  void send(const Request& request, const QByteArray& bytes = {}) {
    process.write(frame(requestControl(request, bytes.size())) + bytes);
    process.waitForBytesWritten();
  }
  Reply receiveReply(const Request& request) {
    const auto length = qFromBigEndian<quint32>(receive(4).constData());
    const auto record = parseControl(receive(length));
    return parseReply(record, receive(replyPayloadSize(record, request)), request);
  }
  SvgRenderResult receiveSvg(const Request& request) { return receiveReply(request).svg; }
};

TEST_F(SvgHelper, CanFinishAfterInspectionWithoutPixels) {
  send(inspect, document);
  const auto result = receiveSvg(inspect);
  EXPECT_EQ(result.inspection.outcome, Outcome::Success);
  EXPECT_EQ(result.inspection.facts.documentSize, QSizeF(7.5, 3.5));
  EXPECT_TRUE(result.image.isNull());
  finish();
}

TEST_F(SvgHelper, RendersRetainedSourceOnlyOnce) {
  send(inspect, document);
  ASSERT_EQ(receiveSvg(inspect).inspection.outcome, Outcome::Success);
  send(render);
  const auto rendered = receiveSvg(render);
  ASSERT_EQ(rendered.image.size(), QSize(128, 60));
  EXPECT_EQ(rendered.image.pixelColor(0, 0), QColor(Qt::red));
  send(render);
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}

TEST_F(SvgHelper, RejectsRenderWithoutInspection) {
  send(render);
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}

TEST_F(SvgHelper, RejectsRenderAfterResourceRejection) {
  send(inspect, "<svg width='24' height='24'><image href='linked.png'/></svg>");
  EXPECT_EQ(receiveSvg(inspect).inspection.outcome, Outcome::Unsupported);
  send(render);
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(SvgHelper, DecodesFourCandidatesThenRendersTheRetainedSvg) {
  send(inspect, document);
  ASSERT_EQ(receiveSvg(inspect).inspection.outcome, Outcome::Success);
  for (int attempt = 0; attempt < 3; ++attempt) {
    send(candidate, "damaged");
    EXPECT_NE(receiveReply(candidate).decoded.outcome, Outcome::Success);
  }
  send(candidate, png(Qt::blue));
  const auto decoded = receiveReply(candidate).decoded;
  ASSERT_EQ(decoded.outcome, Outcome::Success);
  EXPECT_EQ(decoded.image.pixelColor(0, 0), QColor(Qt::blue));
  send(render);
  const auto rendered = receiveSvg(render);
  ASSERT_EQ(rendered.image.size(), QSize(128, 60));
  EXPECT_EQ(rendered.image.pixelColor(0, 0), QColor(Qt::red));
  finish();
}

TEST_F(SvgHelper, RejectsAFifthCandidate) {
  send(inspect, document);
  ASSERT_EQ(receiveSvg(inspect).inspection.outcome, Outcome::Success);
  for (int attempt = 0; attempt < 4; ++attempt) {
    send(candidate, "damaged");
    EXPECT_NE(receiveReply(candidate).decoded.outcome, Outcome::Success);
  }
  send(candidate, png(Qt::blue));
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}

const Request inspectRequest{
    .operation = Operation::Inspect,
    .options = {.limits = limits, .bound = {}},
    .metadata = true,
};
const Request decodeRequest{
    .operation = Operation::Decode,
    .options = {.limits = limits, .bound = {30, 20}},
    .metadata = true,
};
class SessionHelper : public TransactionHelper {
 protected:
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes)
  int transaction_id = 1;
  void SetUp() override {
    process.start(QString::fromLocal8Bit(HELPER_PATH), {"--session"});
    ASSERT_TRUE(process.waitForStarted());
    ASSERT_EQ(receive(1), "R");
    const auto count = qFromBigEndian<quint32>(receive(4).constData());
    const auto ready = parseControl(receive(count));
    EXPECT_EQ(ready["command"], "ready");
    integer(ready, "sessionVersion", 1, 1);
  }
  void send(int sequence, bool retained, const Request& request, const QByteArray& bytes) {
    auto record = requestControl(request, bytes.size());
    record["transactionVersion"] = 1;
    record["sequence"] = sequence;
    record["retainedSource"] = retained;
    record["sessionVersion"] = 1;
    record["transactionId"] = transaction_id;
    process.write(frame(record) + bytes);
    process.waitForBytesWritten();
  }
  Reply reply(int sequence, const Request& request) {
    const auto count = qFromBigEndian<quint32>(receive(4).constData());
    const auto record = parseControl(receive(count));
    integer(record, "sessionVersion", 1, 1);
    integer(record, "transactionId", transaction_id, transaction_id);
    integer(record, "sequence", sequence, sequence);
    return parseReply(record, receive(integer(record, "bytes", 0, limits.decodedBytes)), request);
  }
  void complete(int sequence) {
    process.write(frame(QJsonObject{
        {"sessionVersion", 1},
        {"transactionId", transaction_id},
        {"sequence", sequence},
        {"command", "complete"},
    }));
    process.waitForBytesWritten();
    const auto count = qFromBigEndian<quint32>(receive(4).constData());
    const auto record = parseControl(receive(count));
    integer(record, "transactionId", transaction_id, transaction_id);
    integer(record, "sequence", sequence, sequence);
    EXPECT_EQ(record["command"], "completed");
    EXPECT_TRUE(process.readAllStandardOutput().isEmpty());
    ++transaction_id;
  }
};
TEST_F(SessionHelper, RepeatedTransactionsResetSourcesAndCandidateLimits) {
  for (int number = 0; number < 40; ++number) {
    const auto color = number % 2 != 0 ? QColor(Qt::blue) : QColor(Qt::red);
    send(0, false, inspectRequest, png(color));
    EXPECT_EQ(reply(0, inspectRequest).inspection.orientedSize, QSize(30, 20));
    for (int sequence = 1; sequence <= 4; ++sequence) {
      send(sequence, false, decodeRequest, "invalid PNG");
      EXPECT_EQ(reply(sequence, decodeRequest).decoded.outcome, Outcome::Unsupported);
    }
    send(5, true, decodeRequest, {});
    EXPECT_EQ(reply(5, decodeRequest).decoded.image.pixelColor(0, 0), color);
    complete(6);
    EXPECT_NE(process.state(), QProcess::NotRunning);
  }
}
TEST_F(SessionHelper, RejectsTransactionIdentityReplay) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  complete(1);
  --transaction_id;
  send(0, false, inspectRequest, png(Qt::blue));
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(SessionHelper, RejectsCompletionSequenceMismatch) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  process.write(frame(
      QJsonObject{{"sessionVersion", 1}, {"transactionId", transaction_id}, {"sequence", 0}, {"command", "complete"}}));
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(SessionHelper, RejectsLegacyAcknowledgementInSession) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  process.write("A");
  process.closeWriteChannel();
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(TransactionHelper, RetainsSourceAcrossRejectedCandidates) {
  send(0, false, inspectRequest, png(Qt::red));
  EXPECT_EQ(reply(0, inspectRequest).inspection.orientedSize, QSize(30, 20));
  for (int sequence = 1; sequence <= 4; ++sequence) {
    send(sequence, false, decodeRequest, "invalid PNG");
    EXPECT_EQ(reply(sequence, decodeRequest).decoded.outcome, Outcome::Unsupported);
  }
  send(5, true, decodeRequest, {});
  EXPECT_EQ(reply(5, decodeRequest).decoded.image.pixelColor(0, 0), QColor(Qt::red));
  finish();
}
TEST_F(TransactionHelper, CanSelectCachedPixelsWithoutSourceDecode) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  send(1, false, decodeRequest, png(Qt::blue));
  EXPECT_EQ(reply(1, decodeRequest).decoded.image.pixelColor(0, 0), QColor(Qt::blue));
  finish();
}
TEST_F(TransactionHelper, RejectsRepeatedInspection) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  send(1, false, inspectRequest, png(Qt::red));
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(TransactionHelper, RejectsFifthCandidate) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  for (int sequence = 1; sequence <= 4; ++sequence) {
    send(sequence, false, decodeRequest, "invalid");
    reply(sequence, decodeRequest);
  }
  send(5, false, decodeRequest, "invalid");
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(TransactionHelper, RejectsDecodeAfterSourceDecode) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  send(1, true, decodeRequest, {});
  reply(1, decodeRequest);
  send(2, false, decodeRequest, png(Qt::blue));
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST_F(TransactionHelper, RejectsOutOfOrderIdentity) {
  send(0, false, inspectRequest, png(Qt::red));
  reply(0, inspectRequest);
  send(2, true, decodeRequest, {});
  ASSERT_TRUE(process.waitForFinished());
  EXPECT_NE(process.exitCode(), 0);
}
TEST(SourceTransaction, ActiveExecutionRejectsReentryBeforeChangingCancellation) {
  const auto runtime = qEnvironmentVariable("HN_TRANSACTION_RUNTIME");
  if (runtime.isEmpty()) {
    GTEST_SKIP() << "native runtime required";
  }
  Execution execution(runtime);
  const std::atomic_bool cancelled{false};
  const std::atomic_bool nestedCancellation{true};
  const Request request{.operation = Operation::Inspect, .options = {.limits = limits, .bound = {}}};
  ASSERT_EQ(execution.prepare(cancelled, false).status, RuntimeStatus::Success);
  const auto result = execution.transaction(
      request, png(Qt::red), cancelled, [&](const Inspection&, const TransactionExchange& exchange) {
        EXPECT_FALSE(execution.ready());
        EXPECT_EQ(execution.transaction(request, {}, nestedCancellation).status, RuntimeStatus::Unavailable);
        EXPECT_EQ(execution.retire().status, RuntimeStatus::Unavailable);
        return exchange(decodeRequest, {}, true).decoded;
      });
  ASSERT_EQ(result.status, RuntimeStatus::Success) << result.diagnostic.toStdString();
  ASSERT_TRUE(result.reply);
  EXPECT_EQ(result.reply->decoded.image.pixelColor(0, 0), QColor(Qt::red));
}
TEST(SourceTransaction, ReturnsOnlyFinalPixelsAndSourceFacts) {
  const auto runtime = qEnvironmentVariable("HN_TRANSACTION_RUNTIME");
  if (runtime.isEmpty()) {
    GTEST_SKIP() << "native runtime required";
  }
  std::atomic_bool cancelled{false};
  auto bytes = png(Qt::red);
  QBuffer source(&bytes);
  source.open(QIODevice::ReadOnly);
  auto result = IsolatedClient(runtime).sourceTransaction(
      source, limits, cancelled, [&](const Inspection& inspection, SourceTransaction& transaction) {
        EXPECT_EQ(inspection.orientedSize, QSize(30, 20));
        // Mutating the caller device after capture must not affect source fallback.
        bytes = png(Qt::blue);
        auto rejected = QByteArray("invalid");
        QBuffer candidate(&rejected);
        candidate.open(QIODevice::ReadOnly);
        EXPECT_EQ(transaction.decodeCachedPng(candidate, decodeRequest.options).outcome, Outcome::Unsupported);
        return transaction.decodeSource(decodeRequest.options);
      });
  ASSERT_EQ(result.runtime, RuntimeStatus::Success) << result.diagnostic.toStdString();
  ASSERT_TRUE(result.result);
  EXPECT_EQ(result.result->image.pixelColor(0, 0), QColor(Qt::red));
  EXPECT_EQ(result.result->inspection.orientedSize, QSize(30, 20));
  EXPECT_TRUE(source.isOpen());
}
TEST(SourceTransaction, CancellationAndCallbackFailureDiscardResults) {
  const auto runtime = qEnvironmentVariable("HN_TRANSACTION_RUNTIME");
  if (runtime.isEmpty()) {
    GTEST_SKIP() << "native runtime required";
  }
  for (int mode : {0, 1, 2}) {
    std::atomic_bool cancelled{false};
    auto bytes = png(Qt::red);
    QBuffer source(&bytes);
    source.open(QIODevice::ReadOnly);
    auto result = IsolatedClient(runtime).sourceTransaction(
        source, limits, cancelled, [&](const Inspection&, SourceTransaction& transaction) -> DecodeResult {
          auto decoded = transaction.decodeSource(decodeRequest.options);
          if (mode == 1) {
            cancelled.store(true);
            return decoded;
          }
          if (mode == 2) {
            throw 42;
          }
          throw std::runtime_error("coordination failed");
        });
    EXPECT_EQ(result.runtime, mode == 1 ? RuntimeStatus::Cancelled : RuntimeStatus::ProtocolFailure)
        << result.diagnostic.toStdString();
    EXPECT_FALSE(result.result);
  }
}
TEST(SourceTransaction, CandidateReadCancellationSurvivesBothCoordinators) {
  const auto runtime = qEnvironmentVariable("HN_TRANSACTION_RUNTIME");
  if (runtime.isEmpty()) {
    GTEST_SKIP() << "native runtime required";
  }
  const IsolatedClient client(runtime);
  for (const bool caught : {false, true}) {
    for (const bool svg : {false, true}) {
      std::atomic_bool cancelled{false};
      class Candidate : public QBuffer {
       public:
        explicit Candidate(std::atomic_bool& flag) : flag_(flag) {}

       protected:
        qint64 readData(char* data, qint64 length) override {
          const auto count = QBuffer::readData(data, length);
          flag_.store(true);
          return count;
        }

       private:
        std::atomic_bool& flag_;
      } candidate(cancelled);
      candidate.setData(png(Qt::blue));
      ASSERT_TRUE(candidate.open(QIODevice::ReadOnly));
      QBuffer source;
      source.setData(svg ? QByteArray("<svg width='30' height='20'><rect width='30' height='20'/></svg>")
                         : png(Qt::red));
      ASSERT_TRUE(source.open(QIODevice::ReadOnly));
      auto select = [&](const SvgCacheDecoder& decode) {
        QBuffer first;
        first.setData(png(Qt::red));
        first.open(QIODevice::ReadOnly);
        auto provisional = decode(first, decodeRequest.options);
        EXPECT_FALSE(provisional.image.isNull());
        try {
          decode(candidate, decodeRequest.options);
          ADD_FAILURE() << "candidate cancellation did not interrupt coordination";
        } catch (...) {
          if (!caught) {
            throw;
          }
          // The recorded failure must survive even if the flag is cleared.
          cancelled.store(false);
        }
        return provisional;
      };
      if (svg) {
        const auto result = client.svgSourceTransaction(source, limits.inputBytes, limits.decodedBytes, cancelled,
                                                        [&](const SvgInspection&, const SvgCacheDecoder& decode) {
                                                          select(decode);
                                                          return std::optional<QSize>{QSize(30, 20)};
                                                        });
        EXPECT_EQ(result.runtime, RuntimeStatus::Cancelled) << result.diagnostic.toStdString();
        EXPECT_FALSE(result.result);
      } else {
        const auto result =
            client.sourceTransaction(source, limits, cancelled, [&](const Inspection&, SourceTransaction& transaction) {
              return select([&](QIODevice& device, const DecodeOptions& options) {
                return transaction.decodeCachedPng(device, options);
              });
            });
        EXPECT_EQ(result.runtime, RuntimeStatus::Cancelled) << result.diagnostic.toStdString();
        EXPECT_FALSE(result.result);
      }
      EXPECT_GT(candidate.pos(), 0);
    }
  }
}
TEST(SourceTransaction, CaughtInvalidSequenceStillAborts) {
  const auto runtime = qEnvironmentVariable("HN_TRANSACTION_RUNTIME");
  if (runtime.isEmpty()) {
    GTEST_SKIP() << "native runtime required";
  }
  std::atomic_bool cancelled{false};
  auto bytes = png(Qt::red);
  QBuffer source(&bytes);
  source.open(QIODevice::ReadOnly);
  auto result = IsolatedClient(runtime).sourceTransaction(
      source, limits, cancelled, [&](const Inspection&, SourceTransaction& transaction) {
        auto decoded = transaction.decodeSource(decodeRequest.options);
        try {
          transaction.decodeSource(decodeRequest.options);
        } catch (const std::exception&) {
        }
        return decoded;
      });
  EXPECT_EQ(result.runtime, RuntimeStatus::ProtocolFailure) << result.diagnostic.toStdString();
  EXPECT_FALSE(result.result);
}
TEST(SourceTransaction, StageFailuresDiscardInspectionAndPixels) {
  const auto runtime = qEnvironmentVariable("HN_TRANSACTION_FAULT_RUNTIME");
  if (runtime.isEmpty()) {
    GTEST_SKIP() << "native fault runtime required";
  }
  for (const auto* mode :
       {"txn-crash", "txn-malformed", "txn-partial", "txn-trailing", "txn-identity", "txn-hang", "txn-descendant"}) {
    SCOPED_TRACE(mode);
    std::atomic_bool cancelled{false};
    QByteArray bytes(mode);
    QBuffer source(&bytes);
    source.open(QIODevice::ReadOnly);
    auto result = IsolatedClient(runtime).sourceTransaction(source, limits, cancelled,
                                                            [&](const Inspection&, SourceTransaction& transaction) {
                                                              return transaction.decodeSource(decodeRequest.options);
                                                            });
    const bool timeout = bytes == "txn-hang" || bytes == "txn-descendant";
    EXPECT_EQ(result.runtime, timeout ? RuntimeStatus::Timeout : RuntimeStatus::ProtocolFailure)
        << result.diagnostic.toStdString();
    EXPECT_FALSE(result.result);
    if (result.runtime == RuntimeStatus::CleanupFailure) {
      FAIL() << "stop after unverified cleanup";
    }
  }
}
}  // namespace
int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
