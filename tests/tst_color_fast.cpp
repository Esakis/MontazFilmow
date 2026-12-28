#include "core/Evaluate.h"
#include "media/VideoReader.h"
#include "render/ColorOps.h"
#include "render/CpuFrame.h"

#include <QTest>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

using namespace montaz;

namespace {
media::AvFrame makeImage(int width, int height, bool white)
{
    auto frame = media::makeFrame();
    frame->format = AV_PIX_FMT_RGB24;
    frame->width = width;
    frame->height = height;
    frame->sample_aspect_ratio = {1, 1};
    if (av_frame_get_buffer(frame.get(), 64) < 0) throw std::runtime_error("AVFrame buffer");
    std::mt19937 random(0x653a19u + width * 101u + height);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        auto* p = frame->data[0] + y * frame->linesize[0] + 3 * x;
        for (int c = 0; c < 3; ++c)
            p[c] = white ? 255 : static_cast<unsigned char>(random() & 255);
        // Include all gray levels and exact boundaries alongside random RGB.
        if (!white && y % 3 == 0) p[0] = p[1] = p[2] = static_cast<unsigned char>((x + y * width) & 255);
    }
    return frame;
}

core::VideoEffects effect(double gray, double contrast, double brightness)
{
    core::VideoEffects e;
    e.grayscaleIntensity = gray;
    e.contrast = contrast;
    e.brightness = brightness;
    return e;
}
}

class ColorFastTest : public QObject {
    Q_OBJECT
private slots:
    void opaqueReference();
};

void ColorFastTest::opaqueReference()
{
    struct Size { int sw, sh, dw, dh; core::Fit fit; };
    const std::vector<Size> sizes{
        {1,1,1,1,core::Fit::Contain}, {7,3,7,3,core::Fit::Contain},
        {15,5,15,5,core::Fit::Contain}, {16,5,16,5,core::Fit::Contain},
        {17,5,17,5,core::Fit::Contain}, {31,7,31,7,core::Fit::Contain},
        {32,7,32,7,core::Fit::Contain}, {33,7,33,7,core::Fit::Contain},
        {257,4,257,4,core::Fit::Contain}, {37,19,53,43,core::Fit::Contain},
        {37,19,53,43,core::Fit::Cover}, {19,37,43,53,core::Fit::Contain},
        {19,37,43,53,core::Fit::Cover}, {63,37,97,61,core::Fit::Cover}
    };
    std::vector<core::VideoEffects> effects{
        effect(.6, 1.2, .1), effect(.6, 1.1, .05), effect(1, 2, -1),
        effect(1, 2, 1), effect(0, 0, 0), effect(1, 0, 0),
        effect(0, 2, 0), effect(1, 1, 0), effect(0, 1, -1), effect(0, 1, 1)
    };
    for (double offset : {-1e-12, 0.0, 1e-12})
        effects.push_back(effect(0, 1, .5 / 255.0 + offset));
    std::mt19937 random(0x65ef1234u);
    for (int i = 0; i < 32; ++i)
        effects.push_back(effect(double(random() % 10001) / 10000,
                                 double(random() % 20001) / 10000,
                                 double(int(random() % 20001) - 10000) / 10000));

    for (const auto& size : sizes) {
        auto input = makeImage(size.sw, size.sh, false);
        auto white = makeImage(size.sw, size.sh, true);
        core::FramePlan plan{};
        plan.profile.width = size.dw; plan.profile.height = size.dh; plan.profile.fit = size.fit;
        core::PlannedVideo video{.clip={.rate=core::Rate(1,1)}};
        video.geometry = {size.sw, size.sh, 0};
        plan.video = video;
        const auto base = render::renderCpuFrame(plan, input.get(), false);
        const auto mask = render::renderCpuFrame(plan, white.get(), false);
        QCOMPARE(base.width, size.dw); QCOMPARE(base.height, size.dh);
        QCOMPARE(base.stride, size.dw * 4);
        QCOMPARE(mask.pixels.size(), base.pixels.size());
        for (std::size_t n = 0; n < effects.size(); ++n) {
            const auto& e = effects[n];
            QVERIFY(e.isValid()); QVERIFY(e.hasActiveEffects());
            auto expected = base;
            for (std::size_t i = 0; i < base.pixels.size(); i += 4) {
                if (mask.pixels[i] == 0) continue; // Black bars are outside the image.
                const auto color = render::applyColorEffects({base.pixels[i+2] / 255.0,
                    base.pixels[i+1] / 255.0, base.pixels[i] / 255.0}, e);
                expected.pixels[i] = static_cast<std::uint8_t>(std::lround(color.blue * 255));
                expected.pixels[i+1] = static_cast<std::uint8_t>(std::lround(color.green * 255));
                expected.pixels[i+2] = static_cast<std::uint8_t>(std::lround(color.red * 255));
            }
            plan.video->effects = e;
            const auto actual = render::renderCpuFrame(plan, input.get(), false);
            QCOMPARE(actual.width, expected.width); QCOMPARE(actual.height, expected.height);
            QCOMPARE(actual.stride, expected.stride); QCOMPARE(actual.pixels.size(), expected.pixels.size());
            for (std::size_t i = 0; i < expected.pixels.size(); ++i) {
                if (actual.pixels[i] != expected.pixels[i]) {
                    QFAIL(qPrintable(QString("%1x%2 -> %3x%4 fit=%5 effect=%6 byte=%7 expected=%8 actual=%9")
                        .arg(size.sw).arg(size.sh).arg(size.dw).arg(size.dh).arg(int(size.fit)).arg(n)
                        .arg(i).arg(expected.pixels[i]).arg(actual.pixels[i])));
                }
            }
            plan.video->effects = {};
        }
    }
}

QTEST_APPLESS_MAIN(ColorFastTest)
#include "tst_color_fast.moc"
