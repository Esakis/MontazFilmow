#include "ScrollIntoView.h"
#include "app/DocumentController.h"
#include "app/ClipModel.h"
#include "preview/PreviewItem.h"
#include "audio/AudioMixer.h"
#include "audio/AudioReader.h"
#include <QProcess>
#include <QFile>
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
#include <tuple>

using namespace montaz;
using namespace montaz::core;
using app::EditorController;

namespace {
QString directory() {
  const auto dir =
      QDir(QString::fromUtf8(CORRECTION_OUTPUT_PATH))
          .filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
  return QDir().mkpath(dir) ? dir : QString();
}
QString fixture(const char *name) {
  return QDir(QString::fromUtf8(FIXTURES_PATH))
      .filePath(QString::fromLatin1(name));
}
QString picture(const QString &dir) {
  QImage image(640, 360, QImage::Format_ARGB32);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x) {
      const QColor color =
          y < 180
              ? (x < 320 ? QColor(240, 0, 0, 128) : QColor(0, 240, 0, 255))
              : (x < 320 ? QColor(240, 0, 240, 255) : QColor(240, 240, 0, 255));
      image.setPixelColor(x, y, color);
    }
  const auto path = QDir(dir).filePath("keyframes.png");
  return image.save(path, "PNG") ? path : QString();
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
    qInfo() << "R12 RTX" << QString::fromWCharArray(desc.Description)
            << "LUID" << Qt::hex << desc.AdapterLuid.HighPart << desc.AdapterLuid.LowPart << Qt::dec;
    return device;
  }
  return {};
}
class CorrectionTest : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
  void legacyProject();
  void formula();
  void gpuAgreement();
  void editorAndExport_data();
  void editorAndExport();
  void windowWorkflow();
};


void CorrectionTest::legacyProject() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  EditorController editor;
  app::DocumentController document;
  document.setEditor(&editor);
  editor.importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(), 30000);
  QVERIFY(editor.appendSource(sourceId(editor, 0)));
  const auto id = targetId(editor.project(), 1);
  QVERIFY(editor.setClipColorEffects(id, .3, 1.2, -.1));
  const auto expected = editor.project();
  QVERIFY(editor.setClipColorCorrection(id, .5, 1.2, .3));
  const auto source = QDir(dir).filePath("current.montaz");
  const auto legacy = QDir(dir).filePath("legacy.montaz");
  document.saveFile(QUrl::fromLocalFile(source));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  QFile original(source);
  QVERIFY(original.open(QIODevice::ReadOnly));
  const auto parsed = QJsonDocument::fromJson(original.readAll());
  QVERIFY(parsed.isObject());
  int removed = 0;
  std::function<QJsonValue(const QJsonValue &)> strip = [&](const QJsonValue &value) -> QJsonValue {
    if (value.isArray()) {
      QJsonArray array;
      for (const auto &element : value.toArray()) array.append(strip(element));
      return array;
    }
    if (!value.isObject()) return value;
    auto object = value.toObject();
    if (object.contains(QStringLiteral("effects")) && object.value(QStringLiteral("effects")).isObject()) {
      auto effects = object.value(QStringLiteral("effects")).toObject();
      for (const auto &field : {QStringLiteral("exposureEv"), QStringLiteral("saturation"),
                                QStringLiteral("temperature")}) {
        if (effects.contains(field)) { effects.remove(field); ++removed; }
      }
      object.insert(QStringLiteral("effects"), effects);
    }
    for (auto it = object.begin(); it != object.end(); ++it) it.value() = strip(it.value());
    return object;
  };
  const auto oldObject = strip(parsed.object()).toObject();
  QVERIFY(removed >= 3);
  QFile legacyFile(legacy);
  QVERIFY(legacyFile.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  QVERIFY(legacyFile.write(QJsonDocument(oldObject).toJson(QJsonDocument::Compact)) > 0);
  legacyFile.close();
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(legacy));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == expected, 30000);
  qInfo() << "R12 old project defaults and legacy effects, removed fields" << removed;
  qInfo().noquote() << "R12 legacy project:" << dir;
}
void CorrectionTest::formula() {
  const auto srgbToLinear = [](double x) {
    return x <= .04045 ? x / 12.92 : std::pow((x + .055) / 1.055, 2.4);
  };
  const auto linearToSrgb = [](double x) {
    x = std::clamp(x, 0., 1.);
    return x <= .0031308 ? 12.92 * x : 1.055 * std::pow(x, 1. / 2.4) - .055;
  };
  const std::vector<render::Rgb> samples = {
      {0., 0., 0.}, {.02, .04, .08}, {.18, .35, .7}, {.5, .5, .5}, {.9, .4, .1}, {1., 1., 1.}};
  for (double ev : {-4., -1., 0., 1., 4.}) {
    core::VideoEffects effect;
    effect.exposureEv = ev;
    QVERIFY(effect.isValid());
    for (const auto &input : samples) {
      const auto actual = render::applyColorEffects(input, effect);
      const auto expected = [&](double value) { return linearToSrgb(srgbToLinear(value) * std::exp2(ev)); };
      QVERIFY(std::abs(actual.red - expected(input.red)) < 1e-8);
      QVERIFY(std::abs(actual.green - expected(input.green)) < 1e-8);
      QVERIFY(std::abs(actual.blue - expected(input.blue)) < 1e-8);
    }
  }
  core::VideoEffects gray;
  gray.saturation = 0.;
  const auto desaturated = render::applyColorEffects({.2, .5, .8}, gray);
  QVERIFY(std::abs(desaturated.red - desaturated.green) < 1e-8);
  QVERIFY(std::abs(desaturated.green - desaturated.blue) < 1e-8);
  const auto linearLuminance = .2126 * srgbToLinear(.2) + .7152 * srgbToLinear(.5) +
                               .0722 * srgbToLinear(.8);
  QVERIFY(std::abs(desaturated.red - linearToSrgb(linearLuminance)) < 1e-8);
  qInfo() << "R12 saturation zero" << desaturated.red
          << "linear-luminance reference" << linearToSrgb(linearLuminance);
  for (const auto &[ev, saturation, temperature] :
       {std::tuple<double, double, double>{-.8, 0., -1.}, {.7, .5, .6}, {1., 2., 1.}}) {
    core::VideoEffects combined;
    combined.exposureEv = ev; combined.saturation = saturation; combined.temperature = temperature;
    combined.grayscaleIntensity = .35; combined.contrast = 1.2; combined.brightness = -.08;
    for (const auto &input : samples) {
      const double exposure = std::exp2(ev), warmth = std::exp2(temperature / 2.);
      const double r = srgbToLinear(input.red) * exposure * warmth;
      const double g = srgbToLinear(input.green) * exposure;
      const double b = srgbToLinear(input.blue) * exposure / warmth;
      const double y = .2126 * r + .7152 * g + .0722 * b;
      const double corrected[] = {linearToSrgb(y + saturation * (r - y)),
                                  linearToSrgb(y + saturation * (g - y)),
                                  linearToSrgb(y + saturation * (b - y))};
      const double encodedY = .2126 * corrected[0] + .7152 * corrected[1] + .0722 * corrected[2];
      const auto legacy = [&](double channel) {
        return std::clamp((std::lerp(channel, encodedY, .35) - .5) * 1.2 + .5 - .08, 0., 1.);
      };
      const auto actual = render::applyColorEffects(input, combined);
      QVERIFY(std::abs(actual.red - legacy(corrected[0])) < 1e-8);
      QVERIFY(std::abs(actual.green - legacy(corrected[1])) < 1e-8);
      QVERIFY(std::abs(actual.blue - legacy(corrected[2])) < 1e-8);
    }
  }
  core::VideoEffects warm, cool;
  warm.temperature = 1.;
  cool.temperature = -1.;
  const auto warmer = render::applyColorEffects({.4, .4, .4}, warm);
  const auto cooler = render::applyColorEffects({.4, .4, .4}, cool);
  QVERIFY(warmer.red > warmer.blue);
  QVERIFY(cooler.blue > cooler.red);
  core::VideoEffects bypass;
  bypass.exposureEv = 3.; bypass.saturation = 0.; bypass.temperature = 1.;
  bypass.brightness = .3; bypass.contrast = 1.5; bypass.bypass = true;
  const auto untouched = render::applyColorEffects({.2, .5, .8}, bypass);
  QVERIFY(std::abs(untouched.red - .2) < 1e-8 && std::abs(untouched.green - .5) < 1e-8 &&
          std::abs(untouched.blue - .8) < 1e-8);
}
void CorrectionTest::gpuAgreement() {
  if (qEnvironmentVariableIntValue("MONTAZ_TEST_RTX") != 1)
    QSKIP("Proba GPU wymaga MONTAZ_TEST_RTX=1");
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
  int maximum = 0, cases = 0;
  for (const auto &[ev, saturation, temperature] :
       {std::tuple<double, double, double>{0., 1., 0.}, {-4., 1., 0.}, {4., 1., 0.},
        {-1., 0., -.8}, {1., 2., 1.}, {.75, 1.4, -.4}, {0., .5, .8}}) {
    for (bool legacy : {false, true}) for (bool bypass : {false, true}) {
      auto &effect = plan.video->effects;
      effect = {};
      effect.exposureEv = ev; effect.saturation = saturation; effect.temperature = temperature;
      if (legacy) { effect.grayscaleIntensity = .35; effect.contrast = 1.2; effect.brightness = -.08; }
      effect.bypass = bypass;
      const auto cpu = render::renderCpuFrame(plan, frame);
      QString error;
      const auto surface = pass.renderRgb(plan, input, 1, 1, error);
      QVERIFY2(surface.texture, qPrintable(error));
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
      QVERIFY2(caseMaximum <= 2, qPrintable(QStringLiteral("ev=%1 saturation=%2 temperature=%3 legacy=%4 bypass=%5 max=%6")
                       .arg(ev).arg(saturation).arg(temperature).arg(legacy).arg(bypass).arg(caseMaximum)));
      ++cases;
    }
  }
  QCOMPARE(pass.counters().fullReadbacks, std::uint64_t(cases));
  av_frame_free(&frame);
  qInfo() << "R12 CPU/GPU cases" << cases << "max RGB difference" << maximum;
}

void CorrectionTest::editorAndExport_data() {
  QTest::addColumn<bool>("photo");
  QTest::addColumn<int>("layer");
  QTest::addColumn<bool>("freeze");
  QTest::newRow("video-V1") << false << 1 << false;
  QTest::newRow("photo-V1") << true << 1 << false;
  QTest::newRow("photo-V2") << true << 2 << false;
  QTest::newRow("photo-V3") << true << 3 << false;
  QTest::newRow("freeze-V1") << false << 1 << true;
}
void CorrectionTest::editorAndExport() {
  QFETCH(bool, photo);
  QFETCH(int, layer);
  QFETCH(bool, freeze);
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  const auto png = picture(dir);
  QVERIFY(!png.isEmpty());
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
  const qint64 sampleTime = freeze ? 3000000 : 1000000;
  seek(editor, sampleTime);
  const auto baseline = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  const auto before = editor.project();
  const auto revision = editor.documentRevision();
  QVERIFY(!editor.setClipColorCorrection(id, -4.01, 1., 0.));
  QVERIFY(!editor.setClipColorCorrection(id, 4.01, 1., 0.));
  QVERIFY(!editor.setClipColorCorrection(id, 0., -0.01, 0.));
  QVERIFY(!editor.setClipColorCorrection(id, 0., 2.01, 0.));
  QVERIFY(!editor.setClipColorCorrection(id, 0., 1., -1.01));
  QVERIFY(!editor.setClipColorCorrection(id, 0., 1., 1.01));
  QVERIFY(!editor.setClipColorCorrection(id, std::numeric_limits<double>::quiet_NaN(), 1., 0.));
  QVERIFY(!editor.setClipColorCorrection(id, 0., std::numeric_limits<double>::infinity(), 0.));
  QCOMPARE(editor.documentRevision(), revision);
  QVERIFY(editor.project() == before);
  QVERIFY(editor.setClipColorCorrection(id, .75, .5, .6));
  const auto corrected = editor.project();
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == before);
  QVERIFY(editor.redo());
  QVERIFY(editor.project() == corrected);
  seek(editor, sampleTime);
  const auto preview = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  core::VideoEffects effect;
  effect.exposureEv = .75; effect.saturation = .5; effect.temperature = .6;
  const auto closeColor = [](const QColor &got, int r, int g, int b, int tolerance) {
    return std::abs(got.red() - r) <= tolerance && std::abs(got.green() - g) <= tolerance &&
           std::abs(got.blue() - b) <= tolerance;
  };
  if (photo) {
    const auto transformed = render::applyColorEffects({240. / 255., 0., 0.}, effect);
    const int alpha = 128;
    const int red = qRound(transformed.red * alpha);
    const int green = qRound(transformed.green * alpha);
    const int blue = qRound(transformed.blue * alpha + (layer == 1 ? 0 : 250) * (255 - alpha) / 255.);
    QVERIFY2(closeColor(preview.pixelColor(160, 90), red, green, blue, 8),
             qPrintable(preview.pixelColor(160, 90).name()));
  } else {
    const auto original = baseline.pixelColor(320, 180);
    const auto expected = render::applyColorEffects({original.redF(), original.greenF(), original.blueF()}, effect);
    QVERIFY2(closeColor(preview.pixelColor(320, 180), qRound(expected.red * 255), qRound(expected.green * 255),
                        qRound(expected.blue * 255), 6), qPrintable(preview.pixelColor(320, 180).name()));
  }
  QVERIFY(editor.setClipEffectsBypassed(id, true));
  seek(editor, sampleTime);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), baseline);
  QVERIFY(editor.setClipEffectsBypassed(id, false));
  QVERIFY(editor.setClipColorEffects(id, .35, 1.2, -.08));
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == corrected);
  const auto file = QDir(dir).filePath("correction.montaz");
  document.saveFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy(), 30000);
  QVERIFY2(document.error().isEmpty(), qPrintable(document.error()));
  document.newDocument();
  document.openFile(QUrl::fromLocalFile(file));
  QTRY_VERIFY_WITH_TIMEOUT(!document.busy() && editor.project() == corrected, 30000);
  QTRY_VERIFY_WITH_TIMEOUT(!editor.checkingSources(), 30000);
  seek(editor, sampleTime);
  const auto reference = editor.previewImage().convertToFormat(QImage::Format_ARGB32);
  exporting::RenderSettings settings;
  settings.mode = exporting::RenderMode::Automatic;
  settings.encoder.preference = exporting::EncoderPreference::Cpu;
  const auto output = QDir(dir).filePath("correction.mp4");
  const auto result = exporting::RenderJob(corrected, settings).run(
      std::filesystem::path(output.toStdWString()), [&](const auto &file, const auto &r) {
        return exporting::verifyOutput(file, corrected.profile, r);
      });
  QVERIFY(!result.plan.video.canCopy());
  QCOMPARE(result.videoCopiedPackets, std::uint64_t(0));
  media::VideoReader reader;
  QVERIFY(bool(reader.open(std::filesystem::path(output.toStdWString()))));
  const auto referenceIndex = frameIndexAtOrAfter(sampleTime, Rate(30, 1));
  int count = 0;
  for (;;) {
    const auto decoded = reader.next();
    if (decoded.status == media::VideoReadStatus::EndOfStream) break;
    QVERIFY2(decoded.frame.has_value(), decoded.error.c_str());
    if (count == referenceIndex) {
      const auto cpu = render::renderCpuFrame(*decoded.frame, 640, 360);
      const QImage frame(cpu.pixels.data(), cpu.width, cpu.height, cpu.stride, QImage::Format_ARGB32);
      for (const QPoint point : {QPoint(160, 90), QPoint(480, 90), QPoint(160, 270), QPoint(480, 270)}) {
        const auto actual = frame.pixelColor(point), expected = reference.pixelColor(point);
        QVERIFY2(closeColor(actual, expected.red(), expected.green(), expected.blue(), 25),
                 qPrintable(QStringLiteral("point %1,%2 actual=%3 expected=%4")
                                .arg(point.x()).arg(point.y()).arg(actual.name()).arg(expected.name())));
      }
    }
    ++count;
  }
  QCOMPARE(qint64(count), result.videoFrames);
  QVERIFY(editor.resetClipEffects(id));
  seek(editor, sampleTime);
  QCOMPARE(editor.previewImage().convertToFormat(QImage::Format_ARGB32), baseline);
  QVERIFY(editor.undo());
  QVERIFY(editor.project() == corrected);
  if (!photo && !freeze && layer == 1) {
    QVERIFY(editor.selectClip(id));
    seek(editor, 2000000);
    QVERIFY(editor.splitSelectedClip());
    const auto split = editor.project();
    int matching = 0;
    for (const auto &clip : split.clips)
      if (clip.track == TrackKind::Video && clip.effects.exposureEv == .75 &&
          clip.effects.saturation == .5 && clip.effects.temperature == .6)
        ++matching;
    QCOMPARE(matching, 2);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == corrected);
    QVERIFY(editor.selectClip(id));
    QVERIFY(editor.copySelectedClip());
    seek(editor, 0);
    QVERIFY(editor.pasteClip());
    const auto copied = editor.project();
    matching = 0;
    for (const auto &clip : copied.clips)
      if (clip.track == TrackKind::Video && clip.effects.exposureEv == .75 &&
          clip.effects.saturation == .5 && clip.effects.temperature == .6)
        ++matching;
    QCOMPARE(matching, 2);
    QVERIFY(editor.undo());
    QVERIFY(editor.project() == corrected);
  }
  qInfo().noquote() << "R12 export:" << dir << "photo" << photo << "layer" << layer << "freeze" << freeze;
}

void CorrectionTest::windowWorkflow() {
  const auto dir = directory();
  QVERIFY(!dir.isEmpty());
  QQmlApplicationEngine engine;
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/Montaz/Main.qml")));
  QCOMPARE(engine.rootObjects().size(), 1);
  auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
  QVERIFY(window);
  window->resize(1100, 700);
  QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
  auto *editor = window->findChild<EditorController *>();
  QVERIFY(editor);
  editor->importUrls({QUrl::fromLocalFile(fixture("A.mp4"))});
  QTRY_VERIFY_WITH_TIMEOUT(!editor->importing(), 30000);
  QVERIFY(editor->appendSource(sourceId(*editor, 0)));
  const auto id = targetId(editor->project(), 1);
  QVERIFY(editor->selectClip(id));
  editor->showFilm();
  seek(*editor, 1000000);
  auto *filters = named(window, QStringLiteral("videoColorEffectsButton"));
  QVERIFY(filters && filters->isEnabled());
  QVERIFY(testui::scrollIntoView(window, filters));
  QTest::mouseMove(window, center(filters));
  QTRY_VERIFY_WITH_TIMEOUT(filters->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(filters));
  QTRY_VERIFY_WITH_TIMEOUT(named(window, QStringLiteral("exposureSlider")), 5000);
  const auto slider = [&](const QString &name, Qt::Key key) {
    auto *item = named(window, name);
    QVERIFY2(item, qPrintable(name));
    QVERIFY2(testui::scrollIntoView(window, item), qPrintable(name));
    item->forceActiveFocus();
    QTRY_VERIFY_WITH_TIMEOUT(item->hasActiveFocus(), 5000);
    QTest::keyClick(window, key);
    QTRY_VERIFY_WITH_TIMEOUT(!editor->previewLoading() &&
                             editor->frameRevision() == editor->documentRevision() &&
                             editor->frameGeneration() == editor->requestGeneration(), 30000);
    QVERIFY(!editor->previewImage().isNull());
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
  };
  const auto beforeKeyboard = editor->project();
  slider(QStringLiteral("exposureSlider"), Qt::Key_Right);
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.front().effects.exposureEv != 0., 5000);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == beforeKeyboard);
  slider(QStringLiteral("exposureSlider"), Qt::Key_Right);
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.front().effects.exposureEv != 0., 5000);
  slider(QStringLiteral("saturationSlider"), Qt::Key_Left);
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.front().effects.saturation != 1., 5000);
  slider(QStringLiteral("temperatureSlider"), Qt::Key_Right);
  if (QTest::currentTestFailed()) return;
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.front().effects.temperature != 0., 5000);
  auto *exposure = named(window, QStringLiteral("exposureSlider"));
  QVERIFY(exposure && testui::scrollIntoView(window, exposure));
  const auto beforeDrag = editor->project();
  const auto revision = editor->documentRevision();
  const double position = exposure->property("visualPosition").toDouble();
  const QPoint origin = exposure->mapToScene(QPointF(2. + position * (exposure->width() - 4.),
                                                     exposure->height() / 2.)).toPoint();
  const QPoint destination = exposure->mapToScene(QPointF(exposure->width() * .82,
                                                          exposure->height() / 2.)).toPoint();
  QTest::mouseMove(window, origin);
  QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, origin);
  QMouseEvent drag(QEvent::MouseMove, QPointF(destination), window->mapToGlobal(destination),
                   Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(window, &drag);
  QTest::qWait(100);
  QVERIFY(editor->project() == beforeDrag);
  QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, destination);
  QTRY_VERIFY_WITH_TIMEOUT(editor->project() != beforeDrag, 5000);
  QCOMPARE(editor->documentRevision(), revision + 1);
  QVERIFY(editor->undo());
  QVERIFY(editor->project() == beforeDrag);
  auto *reset = named(window, QStringLiteral("resetVideoEffectsButton"));
  QVERIFY(reset && reset->isEnabled());
  QVERIFY(testui::scrollIntoView(window, reset));
  QTest::mouseMove(window, center(reset));
  QTRY_VERIFY_WITH_TIMEOUT(reset->property("hovered").toBool(), 5000);
  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center(reset));
  QTRY_VERIFY_WITH_TIMEOUT(editor->project().clips.front().effects.exposureEv == 0. &&
                           editor->project().clips.front().effects.saturation == 1. &&
                           editor->project().clips.front().effects.temperature == 0., 5000);
  qInfo().noquote() << "R12 UI:" << dir;
  window->close();
}
QTEST_MAIN(CorrectionTest)
#include "tst_color_correction.moc"
