#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/ClipModel.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "app/EditorController.h"
#include "core/Project.h"
#include "export/RenderJob.h"
#include "export/VerifyOutput.h"
#include "media/VideoReader.h"
#include "render/CpuFrame.h"
#include "render/ColorOps.h"
#include "storage/CubeLut.h"
#include "gpu/CompositePass.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}
#include <QDir>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QStandardPaths>
#include <QMouseEvent>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>
#include <climits>
#include <tuple>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(LUT_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString sourceId(EditorController &editor, int row) {
  auto *model = editor.sourceModel();
  return model->data(model->index(row, 0), app::SourceModel::SourceIdRole)
      .toString();
}
QString targetId(const Project &project, int layer) {
  if (layer > 1) {
    if (layer > 3 || project.videoLayers[layer - 2].empty())
      return {};
    return QString::fromStdString(project.videoLayers[layer - 2].front().id);
  }
  const auto it = std::find_if(
      project.clips.begin(), project.clips.end(),
      [](const Clip &clip) { return clip.track == TrackKind::Video; });
  return it == project.clips.end() ? QString() : QString::fromStdString(it->id);
}
void seek(EditorController &editor, qint64 timeUs) {
  QVERIFY(editor.requestPreview(timeUs));
  QTRY_VERIFY_WITH_TIMEOUT(
      !editor.previewLoading() &&
          editor.frameRevision() == editor.documentRevision() &&
          editor.frameGeneration() == editor.requestGeneration(),
      30000);
  QVERIFY(!editor.previewImage().isNull());
}
QQuickItem *findItem(QQuickItem *root,
                     const std::function<bool(QQuickItem *)> &test) {
  if (test(root))
    return root;
  for (auto *child : root->childItems())
    if (auto *result = findItem(child, test))
      return result;
  return nullptr;
}
QQuickItem *named(QQuickWindow *window, const QString &name) {
  return findItem(window->contentItem(), [&](QQuickItem *item) {
    return item->objectName() == name && item->isVisible();
  });
}
QPoint center(QQuickItem *item) {
  return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
      .toPoint();
}
} // namespace




using Microsoft::WRL::ComPtr;
static ComPtr<ID3D11Device> rtxDevice() {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
  for (UINT i = 0;; ++i) {
    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
    DXGI_ADAPTER_DESC1 desc{};
    if (!adapter || FAILED(adapter->GetDesc1(&desc))) return {};
    if (desc.VendorId != 0x10de || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        !QString::fromWCharArray(desc.Description).contains("RTX", Qt::CaseInsensitive)) continue;
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                 D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, nullptr))) return {};
    qInfo() << "R13 RTX" << QString::fromWCharArray(desc.Description)
            << "LUID" << Qt::hex << desc.AdapterLuid.HighPart << desc.AdapterLuid.LowPart << Qt::dec;
    return device;
  }
  return {};
}

static QString cubeFile(const QString &dir, const QString &name, const QByteArray &text) {
  const auto path = QDir(dir).filePath(name);
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return {};
  if (file.write(text) != text.size()) return {};
  return path;
}
static QByteArray permutationCube(bool extendedDomain = false) {
  QByteArray result = "# R fastest, asymmetric permutation\nTITLE \"R13 synthetic LUT\"\nLUT_3D_SIZE 2\n";
  if (extendedDomain) result += "DOMAIN_MIN -1 -1 -1\nDOMAIN_MAX 2 2 2\n";
  for (int b = 0; b < 2; ++b)
    for (int g = 0; g < 2; ++g)
      for (int r = 0; r < 2; ++r)
        result += QByteArray::number(b) + " " + QByteArray::number(1 - r) + " " + QByteArray::number(g) + "\n";
  return result;
}

static QByteArray nonlinearCube() {
  QByteArray result("TITLE \"nonlinear corners\"\nLUT_3D_SIZE 2\nDOMAIN_MIN -1 -1 -1\nDOMAIN_MAX 2 2 2\n");
  for (int b = 0; b < 2; ++b)
    for (int g = 0; g < 2; ++g)
      for (int r = 0; r < 2; ++r)
        result += QByteArray::number(r * g) + " " + QByteArray::number(g * b) + " " + QByteArray::number(r * b) + "\n";
  return result;
}
static QString sourceImage(const QString &dir) {
  QImage image(640, 360, QImage::Format_ARGB32);
  image.fill(QColor(64, 128, 192, 128));
  for (int y = 0; y < 180; ++y)
    for (int x = 320; x < 640; ++x)
      image.setPixelColor(x, y, QColor(64, 128, 192, 255));
  const auto path = QDir(dir).filePath("lut-source.png");
  return image.save(path, "PNG") ? path : QString();
}

static HWND lutDialog() {
  struct Search { DWORD process; HWND result; } search{GetCurrentProcessId(), nullptr};
  EnumWindows([](HWND window, LPARAM data) -> BOOL {
    auto *search = reinterpret_cast<Search *>(data);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != search->process || !IsWindowVisible(window)) return TRUE;
    wchar_t kind[64] = {}, title[256] = {};
    GetClassNameW(window, kind, 64);
    GetWindowTextW(window, title, 256);
    if (QString::fromWCharArray(kind) == QStringLiteral("#32770") &&
        QString::fromWCharArray(title).startsWith(QStringLiteral("Wybierz tablic\u0119 LUT 3D"))) {
      search->result = window;
      return FALSE;
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&search));
  return search.result;
}
static bool chooseLutFile(HWND dialog, const QString &path) {
  if (!dialog || !IsWindowVisible(dialog)) return false;
  DWORD owner = 0;
  GetWindowThreadProcessId(dialog, &owner);
  if (owner != GetCurrentProcessId()) return false;
  struct Search { HWND edit; LONG bottom; } search{nullptr, LONG_MIN};
  EnumChildWindows(dialog, [](HWND child, LPARAM data) -> BOOL {
    auto *search = reinterpret_cast<Search *>(data);
    if (!IsWindowVisible(child)) return TRUE;
    wchar_t kind[64] = {};
    RECT rect{};
    GetClassNameW(child, kind, 64);
    if (QString::fromWCharArray(kind) == QStringLiteral("Edit") && GetWindowRect(child, &rect) &&
        rect.bottom > search->bottom) {
      search->edit = child;
      search->bottom = rect.bottom;
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&search));
  if (!search.edit) return false;
  const auto nativePath = QDir::toNativeSeparators(path).toStdWString();
  DWORD_PTR result = 0;
  if (!SendMessageTimeoutW(search.edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(nativePath.c_str()),
                           SMTO_ABORTIFHUNG, 2000, &result) || !result) return false;
  const auto ok = GetDlgItem(dialog, IDOK);
  return ok && PostMessageW(ok, BM_CLICK, 0, 0);
}
class LutTest : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
  void parserBounds();
  void trilinear();
  void gpuAgreement();
  void gpuFallbackExport();
  void dedupAndProjectValidation();
  void projectSizeLimit();
  void comparisonLayer();
  void invalidNames();
  void validation();
  void renderAndExport_data();
  void renderAndExport();
  void windowWorkflow();
};


void LutTest::parserBounds() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto source = cubeFile(dir, "permutation.cube", permutationCube(true));
  QVERIFY(!source.isEmpty());
  const auto parsed = storage::loadCubeLut(QUrl::fromLocalFile(source));
  QVERIFY2(parsed.error.isEmpty(), qPrintable(parsed.error));
  QVERIFY(parsed.lut.data);
  QCOMPARE(parsed.lut.data->size(), 2);
  QCOMPARE(parsed.lut.data->samples().size(), size_t(8));
  QCOMPARE(parsed.lut.data->domainMin()[0], -1.);
  QCOMPARE(parsed.lut.data->domainMax()[2], 2.);
  QCOMPARE(parsed.lut.data->samples()[0][0], 0.);
  QCOMPARE(parsed.lut.data->samples()[0][1], 1.);
  QCOMPARE(parsed.lut.data->samples()[1][1], 0.);
  QCOMPARE(parsed.lut.data->samples()[4][0], 1.);
  auto rows = permutationCube().mid(permutationCube().indexOf("LUT_3D_SIZE"));
  rows.replace(" ", "\t");
  rows.replace("\n", "\t# inline comment\r\n");
  const auto spaced = cubeFile(dir, "spaced.cube",
      QByteArray("\xef\xbb\xbf  # BOM and comment\r\n TITLE \"space # title\" # comment\r\n") + rows);
  QVERIFY(!spaced.isEmpty());
  const auto varied = storage::loadCubeLut(QUrl::fromLocalFile(spaced));
  QVERIFY2(varied.error.isEmpty() && varied.lut.data, qPrintable(varied.error));
  QCOMPARE(QString::fromStdString(varied.lut.name), QStringLiteral("space # title"));
  QCOMPARE(varied.lut.data->samples().size(), size_t(8));
  QByteArray largest("# maximum supported size, R fastest\nLUT_3D_SIZE 65\n");
  largest.reserve(65 * 65 * 65 * 6);
  for (int i = 0; i < 65 * 65 * 65; ++i) largest += "0 0 0\n";
  const auto maximum = cubeFile(dir, "maximum.cube", largest);
  QVERIFY(!maximum.isEmpty());
  const auto big = storage::loadCubeLut(QUrl::fromLocalFile(maximum));
  QVERIFY2(big.error.isEmpty(), qPrintable(big.error));
  QVERIFY(big.lut.data);
  QCOMPARE(big.lut.data->size(), 65);
  QCOMPARE(big.lut.data->samples().size(), size_t(65 * 65 * 65));
  qInfo() << "R13 parser 2/65 samples" << parsed.lut.data->samples().size() << big.lut.data->samples().size();
}

void LutTest::trilinear() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto file = cubeFile(dir, "nonlinear.cube", nonlinearCube());
  const auto parsed = storage::loadCubeLut(QUrl::fromLocalFile(file));
  QVERIFY2(parsed.error.isEmpty() && parsed.lut.data, qPrintable(parsed.error));
  for (const double intensity : {0., .3, 1.}) {
    core::VideoEffects effect;
    effect.lut = parsed.lut;
    effect.lut.intensity = intensity;
    for (const auto &input : {render::Rgb{0., 0., 0.}, {.2, .5, .8}, {1., 1., 1.}, {.9, .1, .6}}) {
      const double x = (input.red + 1.) / 3.;
      const double y = (input.green + 1.) / 3.;
      const double z = (input.blue + 1.) / 3.;
      const auto got = render::applyColorEffects(input, effect);
      QVERIFY2(std::abs(got.red - std::lerp(input.red, x * y, intensity)) < 1e-8, "red");
      QVERIFY2(std::abs(got.green - std::lerp(input.green, y * z, intensity)) < 1e-8, "green");
      QVERIFY2(std::abs(got.blue - std::lerp(input.blue, x * z, intensity)) < 1e-8, "blue");
    }
  }
  qInfo() << "R13 nonlinear trilinear interpolation and non-default domain passed";
}
void LutTest::gpuAgreement() {
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
    QSKIP("Proba GPU wymaga MONTAZ_TEST_RTX=1");
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto cube = cubeFile(dir, "gpu.cube", permutationCube(true));
  const auto parsed = storage::loadCubeLut(QUrl::fromLocalFile(cube));
  QVERIFY2(parsed.error.isEmpty() && parsed.lut.data, qPrintable(parsed.error));
  const auto device = rtxDevice();
  QVERIFY(device);
  render::CpuFrame input;
  input.width = 320; input.height = 180; input.stride = 1280;
  input.pixels.resize(size_t(input.stride * input.height));
  for (int y = 0; y < input.height; ++y)
    for (int x = 0; x < input.width; ++x) {
      auto *pixel = input.pixels.data() + y * input.stride + x * 4;
      pixel[0] = x < 160 ? 31 : 173;
      pixel[1] = y < 90 ? 81 : 211;
      pixel[2] = x < 160 ? 219 : 59;
      pixel[3] = 255;
    }
  AVFrame *frame = av_frame_alloc();
  QVERIFY(frame);
  frame->format = AV_PIX_FMT_BGRA; frame->width = 320; frame->height = 180;
  frame->data[0] = input.pixels.data(); frame->linesize[0] = input.stride;
  core::FramePlan plan{};
  plan.profile.width = 320; plan.profile.height = 180;
  core::PlannedVideo video{.clip = {.rate = core::Rate(1, 1)}};
  video.geometry = {320, 180, 0};
  plan.video = video;
  gpu::CompositePass pass(device.Get());
  int maximum = 0, cases = 0, cpuFallbacks = 0, gpuCases = 0;
  for (const double intensity : {0., .5, 1.}) {
    for (bool correction : {false, true}) for (bool bypass : {false, true}) {
      auto &effect = plan.video->effects;
      effect = {};
      effect.lut = parsed.lut;
      effect.lut.intensity = intensity;
      if (correction) { effect.exposureEv = .5; effect.saturation = .8; effect.temperature = -.2; }
      effect.bypass = bypass;
      const auto cpu = render::renderCpuFrame(plan, frame);
      QString error;
      const auto surface = pass.renderRgb(plan, input, 1, 1, error);
      if (effect.hasActiveLut()) {
        QVERIFY(!surface.texture);
        QVERIFY2(error.contains(QStringLiteral("CPU")), qPrintable(error));
        ++cpuFallbacks;
        ++cases;
        continue;
      }
      QVERIFY2(surface.texture, qPrintable(error));
      ++gpuCases;
      const auto gpu = pass.readback(surface).convertToFormat(QImage::Format_ARGB32);
      QVERIFY(!gpu.isNull());
      int caseMaximum = 0;
      for (int y : {20, 70, 110, 160}) for (int x : {20, 100, 200, 300}) {
        const auto *expected = cpu.pixels.data() + y * cpu.stride + x * 4;
        const auto actual = gpu.pixelColor(x, y);
        QCOMPARE(actual.alpha(), 255);
        caseMaximum = std::max({caseMaximum, std::abs(actual.blue() - int(expected[0])),
            std::abs(actual.green() - int(expected[1])), std::abs(actual.red() - int(expected[2]))});
      }
      maximum = std::max(maximum, caseMaximum);
      QVERIFY2(caseMaximum <= 2, qPrintable(QStringLiteral("intensity=%1 correction=%2 bypass=%3 max=%4")
                       .arg(intensity).arg(correction).arg(bypass).arg(caseMaximum)));
      ++cases;
    }
  }
  QCOMPARE(cases, 12);
  QCOMPARE(cpuFallbacks, 4);
  QCOMPARE(pass.counters().fullReadbacks, std::uint64_t(gpuCases));
  av_frame_free(&frame);
  qInfo() << "R13 GPU cases" << gpuCases << "active LUT CPU fallbacks" << cpuFallbacks
          << "max RGB difference" << maximum;
}

void LutTest::gpuFallbackExport() {
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
    QSKIP("Proba NVENC wymaga MONTAZ_TEST_RTX=1");
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto cube = cubeFile(dir, "gpu-export.cube", permutationCube());
  QVERIFY(!cube.isEmpty());
  QVERIFY(rtxDevice());
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.setClipLut(id, QUrl::fromLocalFile(cube), 1.));
  editor.showFilm();
  seek(editor, 1000000);
  const auto reference = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  const auto project = editor.project();
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::FullRender;
  settings.encoder.preference = exporting::EncoderPreference::Nvidia;
  settings.tryD3D11Nvenc = true;
  const auto output = QDir(dir).filePath("gpu-fallback.mp4");
  const auto result = exporting::RenderJob(project, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, project.profile, r);
      });
  QCOMPARE(result.videoEncoder.route, exporting::VideoEncodeRoute::NvencRam);
  QVERIFY2(result.videoEncoder.fallbackReason.find("LUT") != std::string::npos,
           result.videoEncoder.fallbackReason.c_str());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == 30) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      const auto actual = frame.pixelColor(320, 180), expected = reference.pixelColor(320, 180);
      QVERIFY(std::abs(actual.red() - expected.red()) <= 25 &&
              std::abs(actual.green() - expected.green()) <= 25 &&
              std::abs(actual.blue() - expected.blue()) <= 25);
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  qInfo() << "R13 NVENC RAM route" << int(result.videoEncoder.route)
          << "reason" << QString::fromStdString(result.videoEncoder.fallbackReason) << "frames" << count;
  qInfo().noquote() << "R13 GPU export:" << dir;
}

void LutTest::dedupAndProjectValidation() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto cube1 = cubeFile(dir, "one.cube", permutationCube());
  const auto cube2 = cubeFile(dir, "two.cube", permutationCube());
  QVERIFY(!cube1.isEmpty() && !cube2.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  auto videos = [&] {
    std::vector<Clip> result;
    for (const auto &clip : editor.project().clips)
      if (clip.track == TrackKind::Video) result.push_back(clip);
    return result;
  };
  const auto initial = videos();
  QCOMPARE(initial.size(), size_t(2));
  const auto id0 = QString::fromStdString(initial[0].id), id1 = QString::fromStdString(initial[1].id);
  QVERIFY(editor.setClipLut(id0, QUrl::fromLocalFile(cube1), 1.));
  QVERIFY(editor.setClipLut(id1, QUrl::fromLocalFile(cube2), .5));
  const auto applied = editor.project();
  const auto list = videos();
  QVERIFY(list[0].effects.lut.data && list[1].effects.lut.data);
  QCOMPARE(list[0].effects.lut.data.get(), list[1].effects.lut.data.get());
  const auto saved = QDir(dir).filePath("dedup.montaz");
  document.saveFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  QFile input(saved);
  QVERIFY(input.open(QIODevice::ReadOnly));
  auto json = QJsonDocument::fromJson(input.readAll()).object();
  QCOMPARE(json.value(QStringLiteral("luts")).toArray().size(), 1);
  auto legacyJson = json;
  legacyJson.remove(QStringLiteral("luts"));
  std::function<QJsonValue(const QJsonValue &)> stripLut = [&](const QJsonValue &value) -> QJsonValue {
    if (value.isArray()) {
      QJsonArray array;
      for (const auto &element : value.toArray()) array.append(stripLut(element));
      return array;
    }
    if (!value.isObject()) return value;
    auto object = value.toObject();
    object.remove(QStringLiteral("lut"));
    for (auto it = object.begin(); it != object.end(); ++it) it.value() = stripLut(it.value());
    return object;
  };
  legacyJson = stripLut(legacyJson).toObject();
  auto rows = json.value(QStringLiteral("luts")).toArray();
  auto packed = QByteArray::fromBase64(rows[0].toString().toLatin1());
  QVERIFY(packed.size() > 49);
  for (int i = 0; i < 24; ++i) packed[25 + i] = packed[1 + i];
  rows[0] = QString::fromLatin1(packed.toBase64());
  json.insert(QStringLiteral("luts"), rows);
  const auto invalid = QDir(dir).filePath("invalid-domain.montaz");
  QFile corrupted(invalid);
  QVERIFY(corrupted.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QVERIFY(corrupted.write(QJsonDocument(json).toJson(QJsonDocument::Compact)) > 0);
  corrupted.close();
  const auto revision = editor.documentRevision();
  document.openFile(QUrl::fromLocalFile(invalid));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY(!document.error().isEmpty());
  QVERIFY(editor.project() == applied);
  QCOMPARE(editor.documentRevision(), revision);
  document.openFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == applied, 30000);
  const auto reloaded = videos();
  QCOMPARE(reloaded[0].effects.lut.data.get(), reloaded[1].effects.lut.data.get());
  const auto legacy = QDir(dir).filePath("legacy.montaz");
  QFile legacyFile(legacy);
  QVERIFY(legacyFile.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QVERIFY(legacyFile.write(QJsonDocument(legacyJson).toJson(QJsonDocument::Compact)) > 0);
  legacyFile.close();
  auto legacyExpected = applied;
  for (auto &clip : legacyExpected.clips) clip.effects.lut = {};
  document.openFile(QUrl::fromLocalFile(legacy));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == legacyExpected, 30000);
  qInfo() << "R13 LUT dedup shared data and one serialized table; invalid domain rejected; legacy loaded";
  qInfo().noquote() << "R13 dedup:" << dir;
}
void LutTest::projectSizeLimit() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  for (int i = 0; i < 4; ++i) QVERIFY(editor.appendSource(sourceId(editor, 0)));
  std::vector<QString> ids;
  for (const auto &clip : editor.project().clips)
    if (clip.track == TrackKind::Video) ids.push_back(QString::fromStdString(clip.id));
  QCOMPARE(ids.size(), size_t(4));
  for (int i = 0; i < 4; ++i) {
    QByteArray contents("LUT_3D_SIZE 65\n");
    contents.reserve(65 * 65 * 65 * 6 + 100);
    for (int n = 0; n < 65 * 65 * 65 - 1; ++n) contents += "0 0 0\n";
    contents += QByteArray::number(i + 1) + " 0 0\n";
    const auto file = cubeFile(dir, QStringLiteral("large-%1.cube").arg(i), contents);
    QVERIFY(!file.isEmpty());
    const auto before = editor.project();
    const auto rev = editor.documentRevision();
    const bool success = editor.setClipLut(ids[size_t(i)], QUrl::fromLocalFile(file), 1.);
    if (i < 3) {
      QVERIFY2(success, qPrintable(editor.effectsEditError()));
    } else {
      QVERIFY(!success);
      QVERIFY(editor.project() == before);
      QCOMPARE(editor.documentRevision(), rev);
      QVERIFY(!editor.effectsEditError().isEmpty());
      qInfo() << "R13 fourth 65-cube rejected:" << editor.effectsEditError();
    }
  }
  const auto accepted = editor.project();
  const auto saved = QDir(dir).filePath("three-large.montaz");
  document.saveFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 120000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  const auto bytes = QFileInfo(saved).size();
  QVERIFY(bytes > 0 && bytes <= 32LL * 1024 * 1024);
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == accepted, 120000);
  qInfo() << "R13 three distinct 65-cubes saved and reloaded, project bytes" << bytes;
  qInfo().noquote() << "R13 size limit:" << dir;
}


void LutTest::comparisonLayer() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = sourceImage(dir);
  const auto cube = cubeFile(dir, "layer.cube", permutationCube());
  QVERIFY(!png.isEmpty() && !cube.isEmpty());
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(png)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 2);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  const auto main = targetId(editor.project(), 1);
  QVERIFY(editor.setClipColorCorrection(main, -2., 1., 0.));
  editor.showFilm();
  seek(editor, 1000000);
  const auto mainColor = editor.previewImage().pixelColor(160, 90);
  QVERIFY(editor.addVideoLayerClip(sourceId(editor, 1), 2, 0));
  const auto layer = targetId(editor.project(), 2);
  QVERIFY(editor.setClipLut(layer, QUrl::fromLocalFile(cube), 1.));
  QVERIFY(editor.selectVideoLayerClip(layer));
  seek(editor, 1000000);
  const auto filtered = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  const auto project = editor.project();
  const auto revision = editor.documentRevision();
  const bool undo = editor.canUndo(), redo = editor.canRedo();
  QVERIFY(editor.setColorComparison(true));
  QTRY_VERIFY_WITH_TIMEOUT(!editor.previewLoading() && editor.colorComparisonActive() &&
                           editor.frameGeneration() == editor.requestGeneration(), 30000);
  const auto compared = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(compared != filtered);
  const auto actual = compared.pixelColor(160, 90);
  const int alpha = 128;
  const QColor expected(qRound(64 * alpha / 255. + mainColor.red() * (255 - alpha) / 255.),
                        qRound(128 * alpha / 255. + mainColor.green() * (255 - alpha) / 255.),
                        qRound(192 * alpha / 255. + mainColor.blue() * (255 - alpha) / 255.));
  QVERIFY2(std::abs(actual.red() - expected.red()) <= 5 &&
           std::abs(actual.green() - expected.green()) <= 5 &&
           std::abs(actual.blue() - expected.blue()) <= 5,
           qPrintable(QStringLiteral("actual=%1 expected=%2").arg(actual.name(), expected.name())));
  QVERIFY(editor.project() == project);
  QCOMPARE(editor.documentRevision(), revision);
  QCOMPARE(editor.canUndo(), undo);
  QCOMPARE(editor.canRedo(), redo);
  QVERIFY(editor.setColorComparison(false));
  QTRY_COMPARE_WITH_TIMEOUT(editor.previewImage().convertToFormat(QImage::Format_ARGB32), filtered, 30000);
  QVERIFY(editor.project() == project);
  qInfo() << "R13 comparison bypasses only selected V2; V1 correction remains" << actual << expected;
}
void LutTest::invalidNames() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto standard = permutationCube();
  const auto body = standard.mid(standard.indexOf("LUT_3D_SIZE"));
  const std::vector<std::pair<QString, QByteArray>> inputs = {
      {QStringLiteral("title-too-long.cube"), QByteArray("TITLE \"") + QByteArray(5000, 'x') + "\"\n" + body},
      {QStringLiteral("title-1025.cube"), QByteArray("TITLE \"") + QByteArray(1025, 'x') + "\"\n" + body},
      {QStringLiteral("title-spaces.cube"), QByteArray("TITLE \"") + QByteArray(1025, ' ') + "\"\n" + body},
      {QStringLiteral("title-utf8.cube"), QByteArray("TITLE \"") + QString(513, QChar(0x00e9)).toUtf8() + "\"\n" + body},
      {QStringLiteral("title-del.cube"), QByteArray("TITLE \"a") + char(127) + "b\"\n" + body},
      {QStringLiteral("title-control.cube"), QByteArray("TITLE \"a") + char(1) + "b\"\n" + body},
      {QStringLiteral("title-multiline.cube"), "TITLE \"first\nsecond\"\n" + body}};
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  const auto id = targetId(editor.project(), 1);
  const auto before = editor.project();
  const auto beforeRevision = editor.documentRevision();
  for (const auto &[name, contents] : inputs) {
    const auto path = cubeFile(dir, name, contents);
    QVERIFY(!path.isEmpty());
    QVERIFY2(!editor.setClipLut(id, QUrl::fromLocalFile(path), 1.), qPrintable(name));
    QVERIFY(!editor.effectsEditError().isEmpty());
    QVERIFY(editor.project() == before);
    QCOMPARE(editor.documentRevision(), beforeRevision);
  }
  for (const auto &validTitle : {QByteArray(1024, 'x'), QString(512, QChar(0x00e9)).toUtf8()}) {
    const auto path = cubeFile(dir, QStringLiteral("valid-%1.cube").arg(validTitle.startsWith('x') ? "ascii" : "utf8"),
                               QByteArray("TITLE \"") + validTitle + "\"\n" + body);
    QVERIFY(!path.isEmpty());
    QVERIFY2(editor.setClipLut(id, QUrl::fromLocalFile(path), 1.), qPrintable(editor.effectsEditError()));
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == before);
  }
  const auto valid = cubeFile(dir, "valid.cube", permutationCube());
  QVERIFY(editor.setClipLut(id, QUrl::fromLocalFile(valid), 1.));
  const auto applied = editor.project();
  const auto saved = QDir(dir).filePath("valid.montaz");
  document.saveFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  QFile original(saved);
  QVERIFY(original.open(QIODevice::ReadOnly));
  const auto json = QJsonDocument::fromJson(original.readAll()).object();
  QVERIFY(!json.isEmpty());
  const std::vector<QString> names = {
      QString(5000, QLatin1Char('x')), QString(1025, QLatin1Char('x')),
      QString(513, QChar(0x00e9)), QStringLiteral("first\nsecond"),
      QStringLiteral("first\rsecond"), QStringLiteral("first\tsecond"),
      QStringLiteral("first\u0001second"), QStringLiteral("first\u007fsecond")};
  for (size_t i = 0; i < names.size(); ++i) {
    auto modified = json;
    auto clips = modified.value(QStringLiteral("clips")).toArray();
    bool replaced = false;
    for (qsizetype n = 0; n < clips.size(); ++n) {
      auto clip = clips[n].toObject();
      auto effects = clip.value(QStringLiteral("effects")).toObject();
      if (!effects.value(QStringLiteral("lut")).isObject()) continue;
      auto lut = effects.value(QStringLiteral("lut")).toObject();
      lut.insert(QStringLiteral("name"), names[i]);
      effects.insert(QStringLiteral("lut"), lut);
      clip.insert(QStringLiteral("effects"), effects);
      clips[n] = clip;
      replaced = true;
      break;
    }
    QVERIFY(replaced);
    modified.insert(QStringLiteral("clips"), clips);
    const auto path = QDir(dir).filePath(QStringLiteral("invalid-name-%1.montaz").arg(i));
    QFile bad(path);
    QVERIFY(bad.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QVERIFY(bad.write(QJsonDocument(modified).toJson(QJsonDocument::Compact)) > 0);
    bad.close();
    const auto revision = editor.documentRevision();
    document.openFile(QUrl::fromLocalFile(path));
    QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
    QVERIFY2(!document.error().isEmpty(), qPrintable(path));
    QVERIFY(editor.project() == applied);
    QCOMPARE(editor.documentRevision(), revision);
  }
  qInfo() << "R13 long, multiline and control LUT names rejected in cube and project";
  qInfo().noquote() << "R13 invalid names:" << dir;
}
void LutTest::validation() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  const auto id = targetId(editor.project(), 1);
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  const std::vector<std::pair<QString, QByteArray>> invalid = {
      {"small.cube", "LUT_3D_SIZE 1\n0 0 0\n"},
      {"large.cube", "LUT_3D_SIZE 66\n"},
      {"missing.cube", "LUT_3D_SIZE 2\n0 0 0\n"},
      {"extra.cube", permutationCube() + "0 0 0\n"},
      {"nan.cube", "LUT_3D_SIZE 2\nnan 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n"},
      {"inf.cube", "LUT_3D_SIZE 2\ninf 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n0 0 0\n"},
      {"domain.cube", "DOMAIN_MIN 1 1 1\nDOMAIN_MAX 0 0 0\n" + permutationCube()},
      {"1d.cube", "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n"}};
  for (const auto &[name, contents] : invalid) {
    const auto path = cubeFile(dir, name, contents);
    QVERIFY(!path.isEmpty());
    QVERIFY2(!editor.setClipLut(id, QUrl::fromLocalFile(path), 1.), qPrintable(name));
    QVERIFY(editor.project() == before);
    QCOMPARE(editor.documentRevision(), revision);
  }
  const auto valid = cubeFile(dir, "valid.cube", permutationCube());
  QVERIFY(!valid.isEmpty());
  QVERIFY(!editor.setClipLut(id, QUrl::fromLocalFile(valid), -0.01));
  QVERIFY(!editor.setClipLut(id, QUrl::fromLocalFile(valid), 1.01));
  QVERIFY(!editor.setClipLut(id, QUrl::fromLocalFile(valid), std::numeric_limits<double>::quiet_NaN()));
  QVERIFY(!editor.setClipLut(id, QUrl(QStringLiteral("https://example.invalid/table.cube")), 1.));
  QVERIFY(editor.project() == before);
  QVERIFY(editor.setClipLut(id, QUrl::fromLocalFile(valid), 1.));
  const auto applied = editor.project();
  QVERIFY(!editor.setClipLutIntensity(id, -0.01));
  QVERIFY(!editor.setClipLutIntensity(id, 1.01));
  QVERIFY(!editor.setClipLutIntensity(id, std::numeric_limits<double>::infinity()));
  QVERIFY(editor.project() == applied);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == applied);
  qInfo().noquote() << "R13 validation:" << dir;
}

void LutTest::renderAndExport_data() {
  QTest::addColumn<bool>("photo");
  QTest::addColumn<int>("layer");
  QTest::addColumn<bool>("freeze");
  QTest::addColumn<bool>("extendedDomain");
  QTest::newRow("video-V1") << false << 1 << false << false;
  QTest::newRow("photo-V1") << true << 1 << false << false;
  QTest::newRow("photo-V2") << true << 2 << false << true;
  QTest::newRow("photo-V3") << true << 3 << false << false;
  QTest::newRow("freeze-V1") << false << 1 << true << false;
}
void LutTest::renderAndExport() {
  QFETCH(bool, photo);
  QFETCH(int, layer);
  QFETCH(bool, freeze);
  QFETCH(bool, extendedDomain);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = sourceImage(dir);
  const auto cube = cubeFile(dir, "permutation.cube", permutationCube(extendedDomain));
  QVERIFY(!png.isEmpty() && !cube.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4")), QUrl::fromLocalFile(fixture("B.mp4")),
                     QUrl::fromLocalFile(png)});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QCOMPARE(editor.sourceModel()->rowCount(), 3);
  QVERIFY(editor.appendSource(sourceId(editor, layer == 1 ? (photo ? 2 : 0) : 1)));
  QVERIFY(editor.setProjectProfile(640, 360, 30, 1, false));
  if (layer > 1) QVERIFY(editor.addVideoLayerClip(sourceId(editor, 2), layer, 0));
  auto id = targetId(editor.project(), layer);
  QVERIFY(!id.isEmpty());
  editor.showFilm();
  if (freeze) {
    QVERIFY(editor.selectClip(id));
    seek(editor, 2000000);
    QVERIFY(editor.insertFreezeFrame(id, 2000000));
    const auto frozen = editor.project();
    const auto it = std::find_if(frozen.clips.begin(), frozen.clips.end(),
                                 [](const Clip &clip) { return clip.freezeFrame.has_value(); });
    QVERIFY(it != frozen.clips.end());
    id = QString::fromStdString(it->id);
  }
  const qint64 time = freeze ? 3000000 : 1000000;
  seek(editor, time);
  const auto original = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(editor.setClipColorCorrection(id, .5, .8, -.2));
  const auto beforeLut = editor.project();
  seek(editor, time);
  const auto corrected = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(editor.setClipLut(id, QUrl::fromLocalFile(cube), 0.));
  seek(editor, time);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), corrected);
  QVERIFY(editor.setClipLutIntensity(id, .5));
  const auto applied = editor.project();
  seek(editor, time);
  const auto preview = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  core::VideoEffects correction;
  correction.exposureEv = .5; correction.saturation = .8; correction.temperature = -.2;
  auto expectedPixel = [&](const QColor &source, int alpha, const QColor &background) {
    const auto value = render::applyColorEffects({source.redF(), source.greenF(), source.blueF()}, correction);
    const auto coord = [&](double x) { return extendedDomain ? (x + 1.) / 3. : x; };
    const double r = std::lerp(value.red, coord(value.blue), .5);
    const double g = std::lerp(value.green, 1. - coord(value.red), .5);
    const double b = std::lerp(value.blue, coord(value.green), .5);
    const double a = alpha / 255.;
    return QColor(qRound(255 * r * a + background.red() * (1. - a)),
                  qRound(255 * g * a + background.green() * (1. - a)),
                  qRound(255 * b * a + background.blue() * (1. - a)));
  };
  const auto colorsNear = [](QColor a, QColor b, int tolerance) {
    return std::abs(a.red() - b.red()) <= tolerance && std::abs(a.green() - b.green()) <= tolerance &&
           std::abs(a.blue() - b.blue()) <= tolerance;
  };
  const QPoint point = photo ? QPoint(160, 90) : QPoint(320, 180);
  const QColor source = photo ? QColor(64, 128, 192) : original.pixelColor(point);
  const QColor background = layer == 1 ? QColor(0, 0, 0) : QColor(0, 0, 250);
  const QColor expected = expectedPixel(source, photo ? 128 : 255, background);
  QVERIFY2(colorsNear(preview.pixelColor(point), expected, 8),
           qPrintable(QStringLiteral("actual=%1 expected=%2").arg(preview.pixelColor(point).name(), expected.name())));
  if (photo) {
    const auto expectedOpaque = expectedPixel(QColor(64, 128, 192), 255, background);
    QVERIFY2(colorsNear(preview.pixelColor(480, 90), expectedOpaque, 6), qPrintable(preview.pixelColor(480, 90).name()));
  }
  QVERIFY(editor.setClipEffectsBypassed(id, true));
  seek(editor, time);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), original);
  QVERIFY(editor.setClipEffectsBypassed(id, false));
  QVERIFY(editor.project() == applied);
  const auto saved = QDir(dir).filePath("lut-project.montaz");
  document.saveFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  QVERIFY(QFile::remove(cube));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(saved));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == applied, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  seek(editor, time);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), preview);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("lut.mp4");
  const auto result = exporting::RenderJob(applied, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, applied.profile, r);
      });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  const auto referenceIndex = frameIndexAtOrAfter(time, Rate(30, 1));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == referenceIndex) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      QVERIFY2(colorsNear(frame.pixelColor(point), preview.pixelColor(point), 25),
               qPrintable(QStringLiteral("MP4 actual=%1 preview=%2")
                              .arg(frame.pixelColor(point).name(), preview.pixelColor(point).name())));
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  if (!photo && !freeze && layer == 1) {
    QVERIFY(editor.selectClip(id));
    seek(editor, 2000000);
    QVERIFY(editor.splitSelectedClip());
    const auto split = editor.project();
    int matching = 0;
    for (const auto &clip : split.clips)
      if (clip.track == TrackKind::Video && clip.effects.lut.data && clip.effects.lut.intensity == .5)
        ++matching;
    QCOMPARE(matching, 2);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == applied);
    QVERIFY(editor.selectClip(id));
    QVERIFY(editor.copySelectedClip());
    seek(editor, 0);
    QVERIFY(editor.pasteClip());
    const auto copied = editor.project();
    matching = 0;
    for (const auto &clip : copied.clips)
      if (clip.track == TrackKind::Video && clip.effects.lut.data && clip.effects.lut.intensity == .5)
        ++matching;
    QCOMPARE(matching, 2);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == applied);
  }
  QVERIFY(editor.clearClipLut(id));
  seek(editor, time);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), corrected);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == applied);
  QVERIFY(editor.resetClipEffects(id));
  seek(editor, time);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), original);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == applied);
  qInfo().noquote() << "R13 export:" << dir << "photo" << photo << "layer" << layer
                    << "freeze" << freeze << "extended domain" << extendedDomain;
}

void LutTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto cube = cubeFile(dir, "window.cube", permutationCube());
  QVERIFY(!cube.isEmpty());
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  window->requestActivate();
  QTRY_VERIFY_WITH_TIMEOUT(window->isActive(), 5000);
  QObject::connect(window, &QWindow::activeChanged, window, [window] {
    qInfo() << "R30 LUT test window active changed" << window->isActive();
  });
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  editor->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  const auto id = targetId(editor->project(), 1);
  QVERIFY(editor->selectClip(id));
  editor->showFilm();
  seek(*editor, 1000000);
  const auto original = editor->previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(editor->setClipColorCorrection(id, -2., 1., 0.));
  seek(*editor, 1000000);
  const auto corrected = editor->previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(corrected != original);
  auto *filters = named(window, QStringLiteral("videoColorEffectsButton"));
  QVERIFY(filters && filters->isEnabled());
  QVERIFY(testui::scrollIntoView(window, filters));
  QTest::mouseMove(window, center(filters));
  QTRY_VERIFY_WITH_TIMEOUT(filters->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(filters));
  QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("compareColorButton")), 5000);
  const auto compare = [&](const QImage &filtered, const QString &name) {
    auto *button = named(window, QStringLiteral("compareColorButton"));
    QVERIFY(button && button->isEnabled());
    const QRectF bounds(button->mapToScene(QPointF()), QSizeF(button->width(), button->height()));
    QVERIFY(QRectF(QPointF(), QSizeF(window->size())).contains(bounds));
    QTest::mouseMove(window, center(button));
    QTRY_VERIFY_WITH_TIMEOUT(button->property("hovered").toBool(), 5000);
    const auto project = editor->project();
    const auto revision = editor->documentRevision();
    const bool undo = editor->canUndo(), redo = editor->canRedo();
    const auto compareState = [&](const char *when) {
      const auto *focus = window->activeFocusItem();
      qInfo() << "R30 compare" << name << when << "windowActive" << window->isActive()
              << "focus" << (focus ? focus->objectName() : QStringLiteral("<none>"))
              << "hovered" << button->property("hovered") << "down" << button->property("down")
              << "comparison" << editor->colorComparisonActive() << "loading" << editor->previewLoading()
              << "generation/request" << editor->frameGeneration() << editor->requestGeneration()
              << "revision/document" << editor->frameRevision() << editor->documentRevision();
    };
    qInfo().noquote() << "R30 compare evidence:" << dir;
    compareState("before activation");
    if (!window->isActive()) window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window, 5000));
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(name + QStringLiteral("-R30-before-press.png"))));
    QVERIFY(window->isActive());
    compareState("before press");
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, center(button));
    compareState("after press");
    QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), 5000);
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(name + QStringLiteral("-R30-after-press.png"))));
    QTRY_VERIFY_WITH_TIMEOUT(editor->colorComparisonActive() && !editor->previewLoading()
        && editor->frameRevision() == editor->documentRevision()
        && editor->frameGeneration() == editor->requestGeneration(), 30000);
    const auto actualComparison = editor->previewImage().convertToFormat(QImage::Format_ARGB32);
    QCOMPARE(actualComparison.size(), original.size());
    quint64 differenceSum = 0;
    int differenceMax = 0;
    for (int y = 0; y < original.height(); ++y) {
      const auto *a = reinterpret_cast<const QRgb *>(original.constScanLine(y));
      const auto *b = reinterpret_cast<const QRgb *>(actualComparison.constScanLine(y));
      for (int x = 0; x < original.width(); ++x) {
        for (const int delta : {std::abs(qRed(a[x]) - qRed(b[x])), std::abs(qGreen(a[x]) - qGreen(b[x])),
                                std::abs(qBlue(a[x]) - qBlue(b[x]))}) {
          differenceMax = std::max(differenceMax, delta); differenceSum += quint64(delta);
        }
      }
    }
    const double mean = double(differenceSum) / (3.0 * original.width() * original.height());
    auto *previewItem = named(window, QStringLiteral("previewItem"));
    qInfo() << "R30 compare settled" << name << "original center" << original.pixelColor(original.width()/2, original.height()/2)
            << "actual center" << actualComparison.pixelColor(actualComparison.width()/2, actualComparison.height()/2)
            << "max/mean RGB difference" << differenceMax << mean << "proxy" << editor->previewUsesProxy()
            << "gpuStatus" << (previewItem ? previewItem->property("gpuStatus") : QVariant());
    QTRY_COMPARE_WITH_TIMEOUT(editor->previewImage().convertToFormat(QImage::Format_ARGB32), original, 30000);
    QVERIFY(editor->project() == project);
    QCOMPARE(editor->documentRevision(), revision);
    QCOMPARE(editor->canUndo(), undo);
    QCOMPARE(editor->canRedo(), redo);
    if (name == QStringLiteral("lut")) {
      exporting::RenderSettings settings;
      settings.mode = exporting::RenderMode::Automatic;
      settings.encoder.preference = exporting::EncoderPreference::Cpu;
      const auto output = QDir(dir).filePath("compare-held.mp4");
      const auto result = exporting::RenderJob(project, settings).run(
          std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
            return exporting::verifyOutput(file, project.profile, r);
          });
      QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
      media::VideoReader reader;
      QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
      const auto decoded = reader.seek(1000000);
      QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      const auto actual = frame.pixelColor(320, 180), expected = filtered.pixelColor(320, 180);
      QVERIFY(std::abs(actual.red() - expected.red()) <= 25 &&
              std::abs(actual.green() - expected.green()) <= 25 &&
              std::abs(actual.blue() - expected.blue()) <= 25);
      QVERIFY(editor->project() == project);
      QCOMPARE(editor->documentRevision(), revision);
    }
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(name + QStringLiteral("-compare.png"))));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, center(button));
    QTRY_COMPARE_WITH_TIMEOUT(editor->previewImage().convertToFormat(QImage::Format_ARGB32), filtered, 30000);
    button->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), 5000);
    QTest::keyPress(window, Qt::Key_Space);
    QTRY_COMPARE_WITH_TIMEOUT(editor->previewImage().convertToFormat(QImage::Format_ARGB32), original, 30000);
    QTest::keyRelease(window, Qt::Key_Space);
    QTRY_COMPARE_WITH_TIMEOUT(editor->previewImage().convertToFormat(QImage::Format_ARGB32), filtered, 30000);
    QVERIFY(editor->project() == project);
    QCOMPARE(editor->documentRevision(), revision);
  };
  compare(corrected, QStringLiteral("correction"));
  if (QTest::currentTestFailed()) return;
  auto *importButton = named(window, QStringLiteral("lutImportButton"));
  QVERIFY(importButton && importButton->isEnabled());
  QVERIFY(testui::scrollIntoView(window, importButton));
  QTest::mouseMove(window, center(importButton));
  QTRY_VERIFY_WITH_TIMEOUT(importButton->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(importButton));
  HWND dialog = nullptr;
  QTRY_VERIFY_WITH_TIMEOUT((dialog = lutDialog()) != nullptr, 10000);
  QTest::qWait(1000);
  QVERIFY(chooseLutFile(dialog, cube));
  QTRY_VERIFY_WITH_TIMEOUT(lutDialog() == nullptr, 30000);
  window->requestActivate();
  QTRY_VERIFY_WITH_TIMEOUT(window->isActive(), 5000);
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.front().effects.lut.data != nullptr, 5000);
  seek(*editor, 1000000);
  const auto filtered = editor->previewImage().convertToFormat(QImage::Format_ARGB32);
  QVERIFY(filtered != corrected && filtered != original);
  for (const auto &name : {QStringLiteral("lutImportButton"), QStringLiteral("lutIntensitySlider"),
                           QStringLiteral("lutClearButton")}) {
    auto *item = named(window, name);
    QVERIFY2(item, qPrintable(name));
    QVERIFY2(testui::scrollIntoView(window, item), qPrintable(name));
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
  }
  const auto lutApplied = editor->project();
  auto *strength = named(window, QStringLiteral("lutIntensitySlider"));
  QVERIFY(strength && testui::scrollIntoView(window, strength));
  strength->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(strength->hasActiveFocus(), 5000);
  QTest::keyClick(window, Qt::Key_Left);
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() != lutApplied, 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == lutApplied);
  auto *clear = named(window, QStringLiteral("lutClearButton"));
  QVERIFY(clear && testui::scrollIntoView(window, clear));
  QTest::mouseMove(window, center(clear));
  QTRY_VERIFY_WITH_TIMEOUT(clear->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(clear));
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() != lutApplied, 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == lutApplied);
  seek(*editor, 1000000);
  compare(filtered, QStringLiteral("lut"));
  if (QTest::currentTestFailed()) return;
  auto *button = named(window, QStringLiteral("compareColorButton"));
  QVERIFY(button);
  button->forceActiveFocus();
  QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), 5000);
  const auto beforeFocusLoss = editor->project();
  const auto revision = editor->documentRevision();
  QTest::keyPress(window, Qt::Key_Space);
  QTRY_COMPARE_WITH_TIMEOUT(editor->previewImage().convertToFormat(QImage::Format_ARGB32), original, 30000);
  QQuickWindow other;
  other.resize(120, 80);
  other.show();
  QVERIFY(QTest::qWaitForWindowExposed(&other, 5000));
  other.requestActivate();
  QTRY_VERIFY_WITH_TIMEOUT(!window->isActive(), 5000);
  QTRY_COMPARE_WITH_TIMEOUT(editor->previewImage().convertToFormat(QImage::Format_ARGB32), filtered, 30000);
  QVERIFY(editor->project() == beforeFocusLoss);
  QCOMPARE(editor->documentRevision(), revision);
  QTest::keyRelease(window, Qt::Key_Space);
  other.close();
  window->requestActivate();
  qInfo().noquote() << "R13 UI:" << dir;
  window->close();
}
QTEST_MAIN(LutTest)
#include "tst_lut.moc"
