#include "isolated/limits.h"
#include "linked-names.h"
#include "svg_p.h"

#include <QBuffer>
#include <QImageReader>
#include <QPainter>
#include <QRegularExpression>
#include <QSvgRenderer>
#include <QUrl>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cmath>
#include <webp/decode.h>

namespace HolonightImages {
namespace {
bool usable(QSizeF size) {
  return std::isfinite(size.width()) && std::isfinite(size.height()) && size.width() > 0 && size.height() > 0;
}
void reject(SvgInspection& result, SvgResourceReason reason) {
  // A later unsafe reference must never be hidden by an earlier local image.
  if (result.resourceReason == SvgResourceReason::None ||
      result.resourceReason == SvgResourceReason::LocalImageReference) {
    result.resourceReason = reason;
  }
  result.outcome = Outcome::Unsupported;
}
struct LinkedImages;
SvgReferenceKind classify(QStringView reference, LinkedImages* images);
// Charge every image occurrence, including repeated uses of the same payload.
struct LinkedImages {
  QStringList names;
  int occurrences = 0;
  qint64 remaining = Isolation::byteCeiling;
  bool limited = false;

  bool reserve(QImageReader& reader) {
    const auto size = reader.size();
    if (size.isEmpty()) return false;
    // Allow for high bit-depth PNG and Qt's minimum 32-bit allocation accounting.
    const auto depth = reader.imageFormat();
    const auto bytes = depth == QImage::Format_Invalid ? 8 : qMax(4, QImage::toPixelFormat(depth).bitsPerPixel() / 8);
    if (qint64(size.width()) * size.height() > remaining / bytes) {
      limited = true;
      return false;
    }
    remaining -= qint64(size.width()) * size.height() * bytes;
    return true;
  }
  void accept(SvgInspection& result, const QXmlStreamAttribute& attr) {
    const auto value = attr.value();
    if (attr.name() != QLatin1String("href") ||
        (!attr.namespaceUri().isEmpty() && attr.namespaceUri() != QLatin1String("http://www.w3.org/1999/xlink"))) {
      reject(result, SvgResourceReason::ExternalReference);
      return;
    }
    if (value.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)) {
      if (classify(value, this) != SvgReferenceKind::EmbeddedRaster)
        reject(result, SvgResourceReason::InvalidEmbeddedImage);
      return;
    }
    auto name = value.toString();
    if (++occurrences > 256 || name.toUtf8().size() > 1024) {
      limited = true;
      return;
    }
    if (!validLinkedNames({name})) {
      reject(result, SvgResourceReason::ExternalReference);
      return;
    }
    if (!names.contains(name)) names.append(name);
  }
};
SvgReferenceKind classify(QStringView reference, LinkedImages* images) {
  const auto text = reference.trimmed().toString();
  if (text.startsWith(u'#')) {
    return SvgReferenceKind::Fragment;
  }
  if (text.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)) {
    // Qt's image loader recognizes the data scheme case-sensitively.
    if (!text.startsWith(QLatin1String("data:"))) {
      return SvgReferenceKind::Invalid;
    }
    static const QRegularExpression header(QStringLiteral("^data:image/(png|jpeg|gif|webp|bmp);base64,"),
                                           QRegularExpression::CaseInsensitiveOption);
    const auto match = header.match(text);
    if (!match.hasMatch()) {
      return SvgReferenceKind::Invalid;
    }
    const auto decoded = QByteArray::fromBase64Encoding(text.mid(match.capturedLength()).toLatin1(),
                                                        QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
      return SvgReferenceKind::Invalid;
    }
    QBuffer buffer;
    buffer.setData(decoded.decoded);
    buffer.open(QIODevice::ReadOnly);
    const auto format = QImageReader::imageFormat(&buffer);
    if (format != match.captured(1).toLatin1().toLower()) {
      return SvgReferenceKind::Invalid;
    }
    // Qt falls back to a filename when an embedded image cannot decode. Reject
    // damaged data here, before the SVG loader can take that fallback.
    buffer.seek(0);
    QImageReader reader(&buffer, format);
    if ((images && !images->reserve(reader)) || reader.read().isNull()) {
      return SvgReferenceKind::Invalid;
    }
    return SvgReferenceKind::EmbeddedRaster;
  }
  const QUrl url(text, QUrl::StrictMode);
  if (text.isEmpty() || !url.isValid()) {
    return SvgReferenceKind::Invalid;
  }
  if ((url.isRelative() && url.authority().isEmpty()) || (url.isLocalFile() && url.host().isEmpty())) {
    return SvgReferenceKind::LocalFile;
  }
  return SvgReferenceKind::External;
}

void reference(SvgInspection& result, QStringView value, bool image) {
  switch (classifySvgReference(value)) {
    case SvgReferenceKind::Fragment:
      // Qt treats an image href as a filename, even when it starts with '#'.
      // Only use/paint references have document-local fragment semantics.
      if (image) {
        reject(result, SvgResourceReason::ExternalReference);
      }
      return;
    case SvgReferenceKind::EmbeddedRaster:
      if (!image) {
        reject(result, SvgResourceReason::ExternalReference);
      }
      return;
    case SvgReferenceKind::LocalFile:
      reject(result, image ? SvgResourceReason::LocalImageReference : SvgResourceReason::ExternalReference);
      return;
    case SvgReferenceKind::External:
      reject(result, SvgResourceReason::ExternalReference);
      return;
    case SvgReferenceKind::Invalid:
      reject(result, SvgResourceReason::InvalidEmbeddedImage);
      return;
  }
}
void css(SvgInspection& result, QString text) {
  // Conservative CSS subset: escapes can disguise resource keywords. Reject
  // them explicitly rather than attempting to duplicate Qt's CSS parser.
  if (text.contains(u'\\')) {
    reject(result, SvgResourceReason::UnsupportedCss);
    return;
  }
  static const QRegularExpression comments(QStringLiteral("/\\*.*?\\*/"),
                                           QRegularExpression::DotMatchesEverythingOption);
  text.remove(comments);
  if (text.contains(QStringLiteral("/*"))) {
    reject(result, SvgResourceReason::UnsupportedCss);
    return;
  }
  static const QRegularExpression imports(QStringLiteral("@\\s*import\\b"), QRegularExpression::CaseInsensitiveOption);
  if (text.contains(imports)) {
    reject(result, SvgResourceReason::Stylesheet);
    return;
  }
  static const QRegularExpression urls(QStringLiteral("\\burl\\s*\\(([^)]*)\\)"),
                                       QRegularExpression::CaseInsensitiveOption);
  auto matches = urls.globalMatch(text);
  while (matches.hasNext()) {
    auto value = matches.next().captured(1).trimmed();
    if (value.size() >= 2 &&
        ((value.front() == u'\'' && value.back() == u'\'') || (value.front() == u'"' && value.back() == u'"'))) {
      value = value.mid(1, value.size() - 2);
    }
    reference(result, value, false);
  }
  text.remove(urls);
  static const QRegularExpression incompleteUrl(QStringLiteral("\\burl\\s*\\("),
                                                QRegularExpression::CaseInsensitiveOption);
  if (text.contains(incompleteUrl)) {
    reject(result, SvgResourceReason::UnsupportedCss);
  }
}
// Preserve fractional pixel lengths before Qt's integer defaultSize conversion.
std::optional<qreal> pixelLength(QStringView value) {
  auto text = value.trimmed().toString();
  if (text.endsWith(QLatin1String("px"))) {
    text.chop(2);
  }
  bool converted = false;
  const auto number = text.toDouble(&converted);
  if (converted && std::isfinite(number)) {
    return number;
  }
  return std::nullopt;
}
// Preserve the ordered resource-policy checks as one auditable validation pass.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
SvgInspection validate(const QByteArray& bytes, const std::atomic_bool& cancelled, QSvgRenderer* renderer,
                       LinkedImages* images = nullptr) {
  SvgInspection result;
  if (cancelled.load()) {
    result.outcome = Outcome::Cancelled;
    return result;
  }
  QXmlStreamReader xml(bytes);
  bool root = false;
  QString width;
  QString height;
  bool declaredViewBox = false;
  while (!xml.atEnd()) {
    xml.readNext();
    if (cancelled.load()) {
      result.outcome = Outcome::Cancelled;
      return result;
    }
    if (xml.isDTD() && (!xml.entityDeclarations().isEmpty() || !xml.dtdSystemId().isEmpty() ||
                        !xml.dtdPublicId().isEmpty() || xml.text().contains(QLatin1String("<!ENTITY"))))
    // No external subsets or entity declarations; ordinary SVG doctypes are OK.
    {
      reject(result, SvgResourceReason::EntityDeclaration);
    }

    if (xml.isProcessingInstruction() && xml.processingInstructionTarget() == QLatin1String("xml-stylesheet")) {
      reject(result, SvgResourceReason::Stylesheet);
    }
    if (!xml.isStartElement()) {
      continue;
    }
    if (!root) {
      if (xml.name() != QLatin1String("svg") ||
          (!xml.namespaceUri().isEmpty() && xml.namespaceUri() != QLatin1String("http://www.w3.org/2000/svg"))) {
        return result;
      }
      root = true;
      width = xml.attributes().value(QLatin1String("width")).toString();
      height = xml.attributes().value(QLatin1String("height")).toString();
      declaredViewBox = xml.attributes().hasAttribute(QLatin1String("viewBox"));
    }
    // The isolated helper uses QCoreApplication. Qt aborts when live text
    // requests a GUI font database. Keep title, description and style text.
    if (images && (xml.name() == QLatin1String("text") || xml.name() == QLatin1String("textArea") ||
                   xml.name() == QLatin1String("tspan"))) {
      reject(result, SvgResourceReason::FontUnavailable);
    }
    auto animatedAttribute = xml.attributes().value(QLatin1String("attributeName"));
    if (images) animatedAttribute = animatedAttribute.trimmed();
    if (animatedAttribute == QLatin1String("href") || animatedAttribute == QLatin1String("xlink:href") ||
        animatedAttribute == QLatin1String("src") || animatedAttribute == QLatin1String("xml:base") ||
        (images && animatedAttribute.endsWith(QLatin1String(":href")))) {
      reject(result, SvgResourceReason::ExternalReference);
    }
    bool imageSource = false;
    for (const auto& attr : xml.attributes()) {
      if (attr.name() == QLatin1String("href") || attr.name() == QLatin1String("src")) {
        if (images && xml.name() == QLatin1String("image")) {
          if (imageSource) reject(result, SvgResourceReason::ExternalReference);
          imageSource = true;
          images->accept(result, attr);
          if (images->limited) return result;
        } else
          reference(result, attr.value(), xml.name() == QLatin1String("image"));
      } else if (attr.qualifiedName() == QLatin1String("xml:base")) {
        reject(result, SvgResourceReason::ExternalReference);
      } else if (attr.name() == QLatin1String("style") || attr.name() == QLatin1String("fill") ||
                 attr.name() == QLatin1String("stroke") || attr.name() == QLatin1String("filter") ||
                 attr.name() == QLatin1String("clip-path") || attr.name() == QLatin1String("mask") ||
                 attr.name() == QLatin1String("cursor") || attr.name().startsWith(QLatin1String("marker")) ||
                 attr.name() == QLatin1String("from") || attr.name() == QLatin1String("to") ||
                 attr.name() == QLatin1String("values")) {
        css(result, attr.value().toString());
      }
    }
    if (xml.name() == QLatin1String("style")) {
      css(result, xml.readElementText());
    }
  }
  if (xml.hasError() || !root) {
    if (result.resourceReason != SvgResourceReason::EntityDeclaration) {
      result.outcome = Outcome::Damaged;
    }
    return result;
  }
  if (result.resourceReason != SvgResourceReason::None) {
    return result;
  }
  if (!renderer) {
    result.outcome = Outcome::Success;
    return result;
  }
  if (!renderer->load(bytes)) {
    return result;
  }
  if (cancelled.load()) {
    result.outcome = Outcome::Cancelled;
    return result;
  }
  auto& facts = result.facts;
  facts.defaultSize = renderer->defaultSize();
  facts.viewBox = renderer->viewBoxF();
  // For viewBox-only documents Qt rounds its default size to integer pixels.
  if (declaredViewBox && width.isEmpty() && height.isEmpty()) {
    facts.defaultSize = facts.viewBox.size();
  }
  if (auto value = pixelLength(width)) {
    facts.defaultSize.setWidth(*value);
  }
  if (auto value = pixelLength(height)) {
    facts.defaultSize.setHeight(*value);
  }
  facts.documentSize = svgDocumentSize(facts.defaultSize, facts.viewBox);
  if (usable(facts.documentSize)) {
    result.outcome = Outcome::Success;
  }
  return result;
}
QtSvg::Options rendererOptions(SvgAnimation animation) {
  return animation == SvgAnimation::Disabled ? QtSvg::DisableAnimations : QtSvg::NoOption;
}
}  // namespace

SvgSource loadSvg(QIODevice& source, qint64 inputBytes, const std::atomic_bool& cancelled) {
  if (cancelled.load()) {
    return {.outcome = Outcome::Cancelled, .bytes = {}};
  }
  if (inputBytes <= 0) {
    return {.outcome = Outcome::ResourceLimit, .bytes = {}};
  }
  if (!source.isOpen() || !source.isReadable() || source.isSequential() || !source.seek(0)) {
    return {.outcome = Outcome::IoFailure, .bytes = {}};
  }
  if (source.size() > inputBytes) {
    return {.outcome = Outcome::ResourceLimit, .bytes = {}};
  }
  QByteArray bytes;
  std::array<char, 16384> buffer{};
  while (true) {
    if (cancelled.load()) {
      return {.outcome = Outcome::Cancelled, .bytes = {}};
    }
    // Read one extra byte at the limit without overflowing the caller's budget.
    const auto request = std::min<qint64>(inputBytes - bytes.size(), buffer.size() - 1) + 1;
    const auto count = source.read(buffer.data(), request);
    if (count < 0) {
      return {.outcome = Outcome::IoFailure, .bytes = {}};
    }
    if (cancelled.load()) {
      return {.outcome = Outcome::Cancelled, .bytes = {}};
    }
    if (count == 0) {
      break;
    }
    if (count > inputBytes - bytes.size()) {
      return {.outcome = Outcome::ResourceLimit, .bytes = {}};
    }
    bytes.append(buffer.data(), count);
  }
  return {.outcome = Outcome::Success, .bytes = std::move(bytes)};
}

SvgReferenceKind classifySvgReference(QStringView reference) { return classify(reference, nullptr); }
namespace {
// Count the serialized XML first. The second pass emits exactly the same
// tokens, substituting only preflighted data URIs for the attribute values.
class XmlSink final : public QIODevice {
 public:
  QByteArray* output = nullptr;
  qint64 count = 0;
  XmlSink() { open(WriteOnly); }
  qint64 readData(char*, qint64) override { return -1; }
  qint64 writeData(const char* data, qint64 size) override {
    if (size > Isolation::byteCeiling - count) return -1;
    count += size;
    if (output) output->append(data, size);
    return size;
  }
};

bool staticRaster(const QByteArray& data, const QByteArray& format) {
  if (format == "png") {
    qsizetype offset = 8;
    while (offset <= data.size() - 12) {
      const auto length = qFromBigEndian<quint32>(data.constData() + offset);
      auto chunk = QByteArrayView(data).sliced(offset + 4, 4);
      if (chunk == "acTL" || length > data.size() - offset - 12) return false;
      offset += 12LL + length;
      if (chunk == "IEND") return length == 0;
    }
    return false;
  }
  if (format == "webp") {
    WebPBitstreamFeatures features{};
    return WebPGetFeatures(static_cast<const uint8_t*>(static_cast<const void*>(data.constData())), data.size(),
                           &features) == VP8_STATUS_OK &&
           !features.has_animation;
  }
  if (format == "jpeg") return data.endsWith(QByteArray::fromHex("ffd9"));
  return format == "bmp";
}

struct Raster {
  QByteArray format;
  qint64 charge;
};
bool rewrite(const QByteArray& bytes, const QMap<QString, QByteArray>& resources, const QMap<QString, Raster>& rasters,
             LinkedImages& images, QByteArray* output) {
  XmlSink sink;
  sink.output = output;
  QXmlStreamReader xml(bytes);
  QXmlStreamWriter writer(&sink);
  qint64 expansion = 0;
  while (!xml.atEnd()) {
    xml.readNext();
    if (!xml.isStartElement() || xml.name() != QLatin1String("image")) {
      writer.writeCurrentToken(xml);
    } else {
      writer.writeStartElement(xml.qualifiedName().toString());
      for (const auto& ns : xml.namespaceDeclarations())
        writer.writeNamespace(ns.namespaceUri().toString(), ns.prefix().toString());
      for (const auto& attr : xml.attributes()) {
        if (attr.name() != QLatin1String("href")) {
          writer.writeAttribute(attr);
          continue;
        }
        // Qt matches a literal xlink prefix. Use the equivalent SVG href
        // for other prefixes bound to the same validated XLink namespace.
        const auto key =
            attr.prefix() == QLatin1String("xlink") ? attr.qualifiedName().toString() : QStringLiteral("href");
        if (attr.value().startsWith(QLatin1String("data:"))) {
          writer.writeAttribute(key, attr.value().toString());
          continue;
        }
        const auto name = attr.value().toString();
        const auto data = resources.value(name);
        const auto raster = rasters.value(name);
        auto prefix = QByteArray("data:image/") + raster.format + ";base64,";
        if (!output) {
          expansion += prefix.size() + 4 * ((data.size() + 2) / 3);
          if (raster.charge > images.remaining || expansion > Isolation::byteCeiling) return false;
          images.remaining -= raster.charge;
        }
        writer.writeAttribute(key, output ? QString::fromLatin1(prefix + data.toBase64()) : QString{});
      }
    }
    if (writer.hasError() || sink.count > Isolation::byteCeiling - expansion) return false;
  }
  if (!output) return !xml.hasError();
  return !xml.hasError() && sink.count == output->size();
}
}  // namespace
SvgInspection prepareLinkedSvg(QByteArray& bytes, QStringList& names, const QMap<QString, QByteArray>* resources) {
  LinkedImages images;
  auto result = validate(bytes, false, nullptr, &images);
  names.clear();
  auto failure = [](Outcome outcome, SvgResourceReason reason = SvgResourceReason::None) {
    return SvgInspection{.outcome = outcome, .resourceReason = reason, .facts = {}};
  };
  if (images.limited) return failure(Outcome::ResourceLimit);
  if (result.outcome != Outcome::Success)
    return failure(result.outcome,
                   result.outcome == Outcome::Unsupported ? result.resourceReason : SvgResourceReason::None);
  if (!validLinkedNames(images.names)) return failure(Outcome::Unsupported, SvgResourceReason::ExternalReference);
  if (!resources) {
    names = images.names;
    return result;
  }
  if (resources->size() != images.names.size())
    return failure(Outcome::Unsupported, SvgResourceReason::LocalImageReference);
  QMap<QString, Raster> rasters;
  for (const auto& name : images.names) {
    const auto it = resources->constFind(name);
    if (it == resources->end()) return failure(Outcome::Unsupported, SvgResourceReason::LocalImageReference);
    QBuffer buffer;
    buffer.setData(it.value());
    buffer.open(QIODevice::ReadOnly);
    const auto format = QImageReader::imageFormat(&buffer);
    if (!staticRaster(it.value(), format))
      return failure(Outcome::Unsupported, SvgResourceReason::InvalidEmbeddedImage);
    buffer.seek(0);
    QImageReader reader(&buffer, format);
    const auto before = images.remaining;
    if (!images.reserve(reader)) return images.limited ? failure(Outcome::ResourceLimit) : failure(Outcome::Damaged);
    rasters.insert(name, {format, before - images.remaining});
  }
  // Charge per occurrence instead of per unique resource.
  for (const auto& raster : rasters) images.remaining += raster.charge;
  if (!rewrite(bytes, *resources, rasters, images, nullptr)) return failure(Outcome::ResourceLimit);
  // Reject corrupt payloads before allocating expanded XML. The regular SVG
  // validator subsequently checks each serialized data URI before renderer load.
  for (auto [name, raster] : rasters.asKeyValueRange()) {
    QBuffer buffer;
    buffer.setData(resources->value(name));
    buffer.open(QIODevice::ReadOnly);
    const Limits limits{Isolation::byteCeiling, Isolation::byteCeiling / 4, INT_MAX, raster.charge, 1, 1, 1};
    auto decoded = decode(buffer, {.limits = limits, .bound = {}, .orientation = OrientationPolicy::Ignore}, false);
    if (decoded.outcome == Outcome::ResourceLimit) return failure(Outcome::ResourceLimit);
    if (decoded.outcome != Outcome::Success || decoded.inspection.format != raster.format)
      return failure(Outcome::Damaged);
  }
  QByteArray rewritten;
  if (!rewrite(bytes, *resources, rasters, images, &rewritten)) return failure(Outcome::ResourceLimit);
  bytes = std::move(rewritten);
  return result;
}
QSizeF svgDocumentSize(QSizeF defaultSize, QRectF viewBox) {
  if (usable(defaultSize)) {
    return defaultSize;
  }
  if (std::isfinite(viewBox.x()) && std::isfinite(viewBox.y()) && usable(viewBox.size())) {
    return viewBox.size();
  }
  return {};
}
QSize svgPixelSize(QSizeF documentSize, QSize bound) {
  if (!usable(documentSize) || bound.width() <= 0 || bound.height() <= 0) {
    return {};
  }
  const auto scale = std::min(bound.width() / documentSize.width(), bound.height() / documentSize.height());
  const auto width = documentSize.width() * scale;
  const auto height = documentSize.height() * scale;
  if (!std::isfinite(width) || !std::isfinite(height)) {
    return {};
  }
  return {static_cast<int>(std::clamp<qint64>(qRound64(width), 1, bound.width())),
          static_cast<int>(std::clamp<qint64>(qRound64(height), 1, bound.height()))};
}
SvgInspection prepareSvg(QSvgRenderer& renderer, const QByteArray& bytes, const std::atomic_bool& cancelled,
                         SvgAnimation animation) {
  renderer.setOptions(rendererOptions(animation));
  return validate(bytes, cancelled, &renderer);
}
SvgInspection inspectSvg(const QByteArray& bytes, const std::atomic_bool& cancelled, SvgAnimation animation) {
  QSvgRenderer renderer;
  return prepareSvg(renderer, bytes, cancelled, animation);
}
SvgRenderResult rasterizeSvg(const QByteArray& bytes, const SvgRenderOptions& options,
                             const std::atomic_bool& cancelled) {
  QSvgRenderer renderer;
  const auto inspection = prepareSvg(renderer, bytes, cancelled, options.animation);
  return renderPreparedSvg(renderer, inspection, options, cancelled);
}
SvgRenderResult renderPreparedSvg(QSvgRenderer& renderer, const SvgInspection& inspection,
                                  const SvgRenderOptions& options, const std::atomic_bool& cancelled) {
  SvgRenderResult result{.inspection = inspection, .image = {}};
  if (result.inspection.outcome != Outcome::Success) {
    return result;
  }
  const auto size = svgPixelSize(result.inspection.facts.documentSize, options.bound);
  if (size.isEmpty() || options.outputBytes <= 0 ||
      static_cast<qint64>(size.width()) * size.height() > options.outputBytes / 4) {
    result.inspection.outcome = Outcome::ResourceLimit;
    return result;
  }
  QImage image(size, QImage::Format_ARGB32_Premultiplied);
  if (image.isNull()) {
    result.inspection.outcome = Outcome::ResourceLimit;
    return result;
  }
  image.fill(Qt::transparent);
  {
    QPainter painter(&image);
    renderer.render(&painter, QRectF(QPointF{}, size));
  }
  if (cancelled.load()) {
    result.inspection.outcome = Outcome::Cancelled;
  } else {
    result.image = std::move(image);
  }
  return result;
}
}  // namespace HolonightImages
