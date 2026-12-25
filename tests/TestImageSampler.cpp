// CPU 像素转换的离线真值测试。不依赖 OpenGL / ImGui。
#include "Image/FImageCompare.h"
#include "Image/FImageData.h"
#include "Image/FImageFormatDesc.h"
#include "Image/FImageSampler.h"
#include "UI/FProbeTable.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    constexpr int32_t kTestWidth = 4;
    constexpr int32_t kTestHeight = 4;
    constexpr uint8_t kRedLevel = 100;
    constexpr uint8_t kGreenLevel = 40;
    constexpr uint8_t kBlueLevel = 10;
    constexpr int32_t kQuadTestDimension = 12;
    constexpr int32_t kQuadPeriod = 4;
    constexpr int32_t kQuadChannelCount = 3;
    constexpr int32_t kQuadPaddingBytes = 6;
    constexpr float kQuadRedGain = 1.5f;
    constexpr float kQuadEdgeBlue = 50.5f;
    constexpr std::array<float, kQuadPeriod> kQuadBlackLevels{ 5.0f, 10.0f, 20.0f, 30.0f };
    constexpr std::array<int32_t, kQuadPeriod> kQuadPhaseOffsets{ 0, 1, 2, 3 };
    constexpr std::array<int32_t, kQuadChannelCount> kQuadChannelLevels{ kRedLevel, kGreenLevel, kBlueLevel };
    // 独立列出四种 4x4 CFA 真值，不调用生产代码的相位计算生成测试输入。
    constexpr std::array<std::array<int32_t, kQuadPeriod * kQuadPeriod>, kQuadPeriod> kQuadChannelMaps{{
        {{ 0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 2, 2, 1, 1, 2, 2 }},
        {{ 2, 2, 1, 1, 2, 2, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0 }},
        {{ 1, 1, 0, 0, 1, 1, 0, 0, 2, 2, 1, 1, 2, 2, 1, 1 }},
        {{ 1, 1, 2, 2, 1, 1, 2, 2, 0, 0, 1, 1, 0, 0, 1, 1 }},
    }};
    constexpr uint8_t kBoundaryGreen = 70;
    constexpr uint8_t kBoundaryBlue = 48;
    constexpr int32_t kBitsPerByte = 8;
    constexpr int32_t kRawWordBytes = 2;
    constexpr int32_t kRawContainerBits = 16;
    constexpr int32_t kRawEffectiveBits = 10;
    constexpr int32_t kRawHighAlignmentShift =
        kRawContainerBits - kRawEffectiveBits;
    constexpr uint16_t kRawRedLevel = 800;
    constexpr uint16_t kRawGreenLevel = 400;
    constexpr uint16_t kRawBlueLevel = 100;
    constexpr int32_t kRgb10A2TestHeight = 2;
    constexpr int32_t kRgb10A2BytesPerPixel = 4;
    constexpr int32_t kRgb10A2PaddingBytes = 4;
    constexpr int32_t kRgb10A2Stride =
        kTestWidth * kRgb10A2BytesPerPixel + kRgb10A2PaddingBytes;
    constexpr int32_t kRgb10A2RgbMaximum = 1023;
    constexpr int32_t kRgb10A2AlphaMaximum = 3;
    constexpr int32_t kAlphaChannelIndex = 3;
    constexpr int32_t kRgb10A2FirstR = 341;
    constexpr int32_t kRgb10A2FirstG = 682;
    constexpr int32_t kRgb10A2FirstB = 1023;
    constexpr int32_t kRgb10A2FirstA = 2;
    constexpr uint8_t kRgb10A2FirstRgb8R = 85;
    constexpr uint8_t kRgb10A2FirstRgb8G = 170;
    constexpr uint8_t kRgb10A2FirstRgb8B = 255;
    constexpr uint8_t kRgb10A2SecondRgb8R = 255;
    constexpr uint8_t kPaddingSentinel = 0xFF;
    constexpr int32_t kRgbChannelCount = 3;
    constexpr int32_t kByteMaximum = (1 << kBitsPerByte) - 1;
    constexpr float kSourceRgbTolerance = 1e-5f;
    constexpr int32_t kNeutralYuvWidth = 2;
    constexpr int32_t kNeutralYuvHeight = 2;
    constexpr int32_t kNeutralYuvLumaCount = kNeutralYuvWidth * kNeutralYuvHeight;
    constexpr int32_t kNeutralYuvChromaCount = 2;
    constexpr int32_t kNeutralYuvSampleCount = kNeutralYuvLumaCount + kNeutralYuvChromaCount;
    constexpr int32_t kLimitedBlack8 = 16;
    constexpr int32_t kLimitedWhite8 = 235;
    constexpr int32_t kP010HighlightLuma = 800;
    constexpr int32_t kRawMaximum = (1 << kRawEffectiveBits) - 1;
    constexpr int32_t kConfigurableYuvBitDepths[] = { 8, 10, 12, 14, 16 };
    constexpr float kChangedExposureStops = 2.0f;
    constexpr float kChangedReferenceWhiteNits = 400.0f;
    constexpr float kChangedHlgPeakNits = 2000.0f;
    constexpr float kChangedToneMapWhite = 8.0f;

    // word=0xBFFAA955：R=341, G=682, B=1023, A=2。
    // 直接写字节真值，避免测试与实现复制同一个 pack 公式后一起写反位序。
    constexpr std::array<uint8_t, kRgb10A2BytesPerPixel>
        kRgb10A2FirstPixelBytes = { 0x55, 0xA9, 0xFA, 0xBF };
    constexpr std::array<uint8_t, kRgb10A2BytesPerPixel>
        kRgb10A2SecondPixelBytes = { 0xFF, 0x03, 0x00, 0xC0 };

    int gFailures = 0;

    void CheckCondition(const char* Label, bool bCondition)
    {
        std::printf(
            "%-34s %s\n",
            Label,
            bCondition ? "OK" : "**FAIL**");

        if (!bCondition)
        {
            ++gFailures;
        }
    }

    bool RgbNear(const float Actual[kRgbChannelCount], float R, float G, float B)
    {
        return std::fabs(Actual[0] - R) <= kSourceRgbTolerance
            && std::fabs(Actual[1] - G) <= kSourceRgbTolerance
            && std::fabs(Actual[2] - B) <= kSourceRgbTolerance;
    }

    void StoreLittleEndianWord(uint8_t* Destination, int32_t Code, int32_t SampleShift)
    {
        const uint16_t stored = static_cast<uint16_t>(Code << SampleShift);
        Destination[0] = static_cast<uint8_t>(stored);
        Destination[1] = static_cast<uint8_t>(stored >> kBitsPerByte);
    }

    void MakeNeutralYuv16(
        FImageData& Image,
        EImageFormat Format,
        int32_t BitDepth,
        int32_t SampleShift,
        int32_t LumaCode)
    {
        Image.SetSize(kNeutralYuvWidth, kNeutralYuvHeight);
        Image.SetFormat(Format);
        Image.SetStride(kNeutralYuvWidth * kRawWordBytes);
        if (Format != EImageFormat::P010)
        {
            Image.SetSampleLayout(BitDepth, SampleShift);
        }
        Image.AllocatePixelData(kNeutralYuvSampleCount * kRawWordBytes);

        // 中性色独立于矩阵的 Kr/Kb，真值只由范围还原和有效位深决定。
        const int32_t chromaCenter = 1 << (BitDepth - 1);
        for (int32_t index = 0; index < kNeutralYuvSampleCount; ++index)
        {
            StoreLittleEndianWord(
                Image.GetPixelData() + index * kRawWordBytes,
                index < kNeutralYuvLumaCount ? LumaCode : chromaCenter,
                SampleShift);
        }
    }

    void GetRedOrigin(EBayerPattern Pattern, int32_t& OutX, int32_t& OutY)
    {
        switch (Pattern)
        {
        case EBayerPattern::RGGB: OutX = 0; OutY = 0; break;
        case EBayerPattern::BGGR: OutX = 1; OutY = 1; break;
        case EBayerPattern::GRBG: OutX = 1; OutY = 0; break;
        case EBayerPattern::GBRG: OutX = 0; OutY = 1; break;
        }
    }

    void MakeConstantColorBayer(FImageData& Image, EBayerPattern Pattern)
    {
        Image.SetSize(kTestWidth, kTestHeight);
        Image.SetFormat(EImageFormat::Bayer8);
        Image.SetStride(kTestWidth);
        Image.AllocatePixelData(static_cast<size_t>(kTestWidth) * kTestHeight);

        int32_t redX = 0;
        int32_t redY = 0;
        GetRedOrigin(Pattern, redX, redY);

        uint8_t* data = Image.GetPixelData();

        for (int32_t y = 0; y < kTestHeight; ++y)
        {
            for (int32_t x = 0; x < kTestWidth; ++x)
            {
                const int32_t dx = (x - redX) & 1;
                const int32_t dy = (y - redY) & 1;

                uint8_t level = kGreenLevel;

                if (dx == 0 && dy == 0)
                {
                    level = kRedLevel;
                }
                else if (dx == 1 && dy == 1)
                {
                    level = kBlueLevel;
                }

                data[static_cast<size_t>(y) * kTestWidth + x] = level;
            }
        }
    }

    void CheckRgb(
        const char* Label,
        const std::vector<uint8_t>& Rgb,
        int32_t X,
        int32_t Y,
        uint8_t ExpectedR,
        uint8_t ExpectedG,
        uint8_t ExpectedB)
    {
        const size_t offset = (static_cast<size_t>(Y) * kTestWidth + X) * 3;
        const bool passed =
            offset + 2 < Rgb.size() &&
            Rgb[offset + 0] == ExpectedR &&
            Rgb[offset + 1] == ExpectedG &&
            Rgb[offset + 2] == ExpectedB;

        std::printf(
            "%-34s got=(%3d,%3d,%3d) want=(%3d,%3d,%3d) %s\n",
            Label,
            offset + 2 < Rgb.size() ? Rgb[offset + 0] : 0,
            offset + 2 < Rgb.size() ? Rgb[offset + 1] : 0,
            offset + 2 < Rgb.size() ? Rgb[offset + 2] : 0,
            ExpectedR,
            ExpectedG,
            ExpectedB,
            passed ? "OK" : "**FAIL**");

        if (!passed)
        {
            ++gFailures;
        }
    }

    void TestPattern(EBayerPattern Pattern, const char* PatternName)
    {
        FImageData image;
        MakeConstantColorBayer(image, Pattern);

        FDisplaySettings display;
        std::vector<uint8_t> rgb;

        if (!FImageSampler::ConvertToRgb8(image, display, Pattern, rgb))
        {
            ++gFailures;
            std::printf("%-34s **FAIL** ConvertToRgb8 返回 false\n", PatternName);

            return;
        }

        // 中央 2x2 恰好覆盖 R、B 与两个方向的 G 插值分支。
        for (int32_t y = 1; y <= 2; ++y)
        {
            for (int32_t x = 1; x <= 2; ++x)
            {
                const std::string label =
                    std::string(PatternName) + " center(" +
                    std::to_string(x) + "," + std::to_string(y) + ")";

                CheckRgb(label.c_str(), rgb, x, y, kRedLevel, kGreenLevel, kBlueLevel);

                FPixelSample sample;
                CheckCondition(
                    (label + " source RGB").c_str(),
                    FImageSampler::SamplePixel(image, x, y, display, Pattern, sample)
                    && RgbNear(sample.SourceRgb,
                               static_cast<float>(kRedLevel) / kByteMaximum,
                               static_cast<float>(kGreenLevel) / kByteMaximum,
                               static_cast<float>(kBlueLevel) / kByteMaximum));
            }
        }

        if (Pattern == EBayerPattern::RGGB)
        {
            // GPU shader 的 Fetch() 会钳制越界坐标；左上角真值可锁定 CPU 同样的边界规则。
            CheckRgb(
                "RGGB clamped edge(0,0)",
                rgb,
                0,
                0,
                kRedLevel,
                kBoundaryGreen,
                kBoundaryBlue);
        }
    }

    void MakeQuadBayer(FImageData& Image, EImageFormat Format, EBayerPattern Pattern)
    {
        Image.SetSize(kQuadTestDimension, kQuadTestDimension);
        Image.SetFormat(Format);
        const int32_t bytesPerPixel = FImageFormatDesc::GetPlane0BytesPerPixel(Format);
        const int32_t stride = kQuadTestDimension * bytesPerPixel + kQuadPaddingBytes;
        Image.SetStride(stride);
        Image.AllocatePixelData(static_cast<size_t>(stride) * kQuadTestDimension);
        std::fill_n(Image.GetPixelData(), Image.GetPixelDataSize(), kPaddingSentinel);
        const auto& channels = kQuadChannelMaps[static_cast<size_t>(Pattern)];
        for (int32_t y = 0; y < kQuadTestDimension; ++y)
        {
            for (int32_t x = 0; x < kQuadTestDimension; ++x)
            {
                const int32_t channel = channels[(y % kQuadPeriod) * kQuadPeriod + x % kQuadPeriod];
                const int32_t offset = kQuadPhaseOffsets[(y & 1) * 2 + (x & 1)];
                const int32_t code = kQuadChannelLevels[channel] + offset;
                uint8_t* destination = Image.GetPixelData() + static_cast<size_t>(y) * stride + x * bytesPerPixel;
                if (bytesPerPixel == 1) { *destination = static_cast<uint8_t>(code); }
                else { StoreLittleEndianWord(destination, code, 0); }
            }
        }
    }

    void TestQuadBayer()
    {
        const EImageFormat formats[] = {
            EImageFormat::QuadBayer8, EImageFormat::QuadBayer10, EImageFormat::QuadBayer12,
            EImageFormat::QuadBayer14, EImageFormat::QuadBayer16 };
        const EBayerPattern patterns[] = {
            EBayerPattern::RGGB, EBayerPattern::BGGR, EBayerPattern::GRBG, EBayerPattern::GBRG };
        FDisplaySettings display;
        for (EImageFormat format : formats)
        {
            for (EBayerPattern pattern : patterns)
            {
                FImageData image;
                MakeQuadBayer(image, format, pattern);
                const float maximum = static_cast<float>((1 << image.GetSourceBitDepth()) - 1);
                bool bCorrect = true;
                for (int32_t y = kQuadPeriod; y < kQuadPeriod * 2; ++y)
                {
                    for (int32_t x = kQuadPeriod; x < kQuadPeriod * 2; ++x)
                    {
                        FPixelSample sample;
                        const int32_t offset = kQuadPhaseOffsets[(y & 1) * 2 + (x & 1)];
                        const int32_t channel = kQuadChannelMaps[static_cast<size_t>(pattern)]
                            [(y % kQuadPeriod) * kQuadPeriod + x % kQuadPeriod];
                        const char* labels[] = { "R", "G", "B" };
                        bCorrect &= FImageSampler::SamplePixel(image, x, y, display, pattern, sample)
                            && RgbNear(sample.SourceRgb, (kRedLevel + offset) / maximum,
                                (kGreenLevel + offset) / maximum, (kBlueLevel + offset) / maximum)
                            && sample.Count == 1 && sample.Values[0] == kQuadChannelLevels[channel] + offset
                            && std::string(sample.Labels[0]) == labels[channel];
                    }
                }
                const std::string label = std::string(FImageFormatDesc::Get(format).Name) +
                    " pattern " + std::to_string(static_cast<int32_t>(pattern));
                CheckCondition((label + " 四个块内位置与 RAW 读数").c_str(), bCorrect);
                std::vector<uint8_t> rgb;
                CheckCondition((label + " 导出保持原始尺寸").c_str(),
                    FImageSampler::ConvertToRgb8(image, display, pattern, rgb) &&
                    rgb.size() == static_cast<size_t>(kQuadTestDimension) * kQuadTestDimension * kRgbChannelCount);
            }
        }

        FImageData image;
        MakeQuadBayer(image, EImageFormat::QuadBayer8, EBayerPattern::RGGB);
        FPixelSample edge;
        const int32_t phaseOffset = kQuadPhaseOffsets.back();
        CheckCondition("Quad Bayer 边界保留块内位置",
            FImageSampler::SamplePixel(image, 1, 1, display, EBayerPattern::RGGB, edge) &&
            RgbNear(edge.SourceRgb, static_cast<float>(kRedLevel + phaseOffset) / kByteMaximum,
                static_cast<float>(kBoundaryGreen + phaseOffset) / kByteMaximum, kQuadEdgeBlue / kByteMaximum));

        // 四个不同黑电平必须按颜色块应用，不能误按原始像素的奇偶位置索引。
        display.Raw.bEnabled = true;
        display.Raw.bEncodeSrgb = false;
        display.Raw.BlackLevel = kQuadBlackLevels;
        display.Raw.WhiteBalance[0] = kQuadRedGain;
        FPixelSample corrected;
        const float red = (kRedLevel + phaseOffset - kQuadBlackLevels[0]) /
            (kByteMaximum - kQuadBlackLevels[0]) * kQuadRedGain;
        const float green = ((kGreenLevel + phaseOffset - kQuadBlackLevels[1]) /
            (kByteMaximum - kQuadBlackLevels[1]) + (kGreenLevel + phaseOffset - kQuadBlackLevels[2]) /
            (kByteMaximum - kQuadBlackLevels[2])) / 2.0f;
        CheckCondition("Quad Bayer 分块黑电平与白平衡",
            FImageSampler::SamplePixel(image, kQuadPeriod + 1, kQuadPeriod + 1,
                display, EBayerPattern::RGGB, corrected) && RgbNear(corrected.SourceRgb, red, green, 0.0f));
    }

    void MakeEquivalentBayer16(
        FImageData& Image,
        int32_t SampleShift)
    {
        Image.SetSize(kTestWidth, kTestHeight);
        Image.SetFormat(EImageFormat::Bayer16);
        Image.SetStride(kTestWidth * kRawWordBytes);
        Image.SetSampleLayout(kRawEffectiveBits, SampleShift);
        Image.AllocatePixelData(
            static_cast<size_t>(kTestWidth) *
            kTestHeight *
            kRawWordBytes);

        uint8_t* data = Image.GetPixelData();

        for (int32_t y = 0; y < kTestHeight; ++y)
        {
            for (int32_t x = 0; x < kTestWidth; ++x)
            {
                const int32_t dx = x & 1;
                const int32_t dy = y & 1;
                uint16_t level = kRawGreenLevel;

                if (dx == 0 && dy == 0)
                {
                    level = kRawRedLevel;
                }
                else if (dx == 1 && dy == 1)
                {
                    level = kRawBlueLevel;
                }

                const uint16_t stored =
                    static_cast<uint16_t>(level << SampleShift);
                const size_t offset =
                    (static_cast<size_t>(y) * kTestWidth + x) *
                    kRawWordBytes;
                data[offset] = static_cast<uint8_t>(stored);
                data[offset + 1] =
                    static_cast<uint8_t>(stored >> kBitsPerByte);
            }
        }
    }

    void TestBayer16AlignmentEquivalence()
    {
        FImageData lowAligned;
        FImageData highAligned;
        MakeEquivalentBayer16(lowAligned, 0);
        MakeEquivalentBayer16(
            highAligned,
            kRawHighAlignmentShift);

        FDisplaySettings display;
        std::vector<uint8_t> lowRgb;
        std::vector<uint8_t> highRgb;
        const bool bLowConverted =
            FImageSampler::ConvertToRgb8(
                lowAligned,
                display,
                EBayerPattern::RGGB,
                lowRgb);
        const bool bHighConverted =
            FImageSampler::ConvertToRgb8(
                highAligned,
                display,
                EBayerPattern::RGGB,
                highRgb);

        CheckCondition(
            "Bayer16 低位对齐转换成功",
            bLowConverted);
        CheckCondition(
            "Bayer16 高位对齐转换成功",
            bHighConverted);
        CheckCondition(
            "高低位对齐产生相同 RGB 画面",
            !lowRgb.empty() && lowRgb == highRgb);

        FPixelSample lowSample;
        FPixelSample highSample;
        const bool bLowSampled =
            FImageSampler::SamplePixel(
                lowAligned,
                0,
                0,
                display,
                EBayerPattern::RGGB,
                lowSample);
        const bool bHighSampled =
            FImageSampler::SamplePixel(
                highAligned,
                0,
                0,
                display,
                EBayerPattern::RGGB,
                highSample);
        CheckCondition(
            "高低位对齐返回相同原始读数",
            bLowSampled &&
            bHighSampled &&
            lowSample.Values[0] == kRawRedLevel &&
            highSample.Values[0] == kRawRedLevel);
        CheckCondition(
            u8"Bayer16 源 RGB 保留有效位深",
            bLowSampled && bHighSampled
            && std::fabs(lowSample.SourceRgb[0]
                         - static_cast<float>(kRawRedLevel) / kRawMaximum) <= kSourceRgbTolerance
            && RgbNear(highSample.SourceRgb,
                       lowSample.SourceRgb[0], lowSample.SourceRgb[1], lowSample.SourceRgb[2]));
    }

    void TestP010SourceRgbBeforeDisplay()
    {
        FImageData image;
        MakeNeutralYuv16(image, EImageFormat::P010,
                         kRawEffectiveBits, kRawHighAlignmentShift, kP010HighlightLuma);
        FDisplaySettings display;
        display.ColorSpace = EColorSpace::BT2020;
        display.Primaries = EColorPrimaries::BT2020;
        display.Transfer = EColorTransfer::HLG;
        display.ColorRange = EColorRange::Limited;
        display.ToneMap = EToneMapOperator::Clip;

        const int32_t rangeScale = 1 << (kRawEffectiveBits - kBitsPerByte);
        const float expectedCode = static_cast<float>(kP010HighlightLuma - kLimitedBlack8 * rangeScale)
            / ((kLimitedWhite8 - kLimitedBlack8) * rangeScale);
        FPixelSample sample;
        const bool bSampled = FImageSampler::SamplePixel(
            image, 0, 0, display, EBayerPattern::RGGB, sample);
        CheckCondition(
            u8"P010 高位对齐返回 10bit 源码值",
            bSampled && sample.MaxValue == kRawMaximum
            && sample.Values[0] == kP010HighlightLuma
            && RgbNear(sample.SourceRgb, expectedCode, expectedCode, expectedCode));
        CheckCondition(
            u8"HLG 高光显示裁白而源 RGB 保留",
            bSampled && RgbNear(sample.Rgb, 1.0f, 1.0f, 1.0f)
            && RgbNear(sample.SourceRgb, expectedCode, expectedCode, expectedCode));

        for (const EColorTransfer transfer : {
                 EColorTransfer::SDR, EColorTransfer::BT1886, EColorTransfer::Linear,
                 EColorTransfer::PQ, EColorTransfer::HLG })
        {
            FDisplaySettings changed = display;
            changed.Transfer = transfer;
            changed.Primaries = EColorPrimaries::DisplayP3;
            changed.ExposureStops = kChangedExposureStops;
            changed.ReferenceWhiteNits = kChangedReferenceWhiteNits;
            changed.HlgPeakNits = kChangedHlgPeakNits;
            changed.ToneMap = EToneMapOperator::Reinhard;
            changed.ToneMapWhite = kChangedToneMapWhite;
            changed.bShowOutOfRange = true;
            FPixelSample changedSample;
            CheckCondition(
                u8"显示设置变化不改变源 RGB 码值",
                FImageSampler::SamplePixel(image, 0, 0, changed, EBayerPattern::RGGB, changedSample)
                && RgbNear(changedSample.SourceRgb, expectedCode, expectedCode, expectedCode));
        }
    }

    void TestConfigurableYuvSourceBitDepth()
    {
        FDisplaySettings display;
        display.ColorRange = EColorRange::Full;
        for (const int32_t bitDepth : kConfigurableYuvBitDepths)
        {
            const int32_t maximum = (1 << bitDepth) - 1;
            const int32_t middleCode = 1 << (bitDepth - 1);
            for (const int32_t shift : { 0, kRawContainerBits - bitDepth })
            {
                for (const int32_t lumaCode : { middleCode, maximum })
                {
                    FImageData image;
                    MakeNeutralYuv16(image, EImageFormat::YUV420SP16, bitDepth, shift, lumaCode);
                    FPixelSample sample;
                    const float expected = static_cast<float>(lumaCode) / maximum;
                    const std::string label = "YUV420SP16 " + std::to_string(bitDepth)
                        + "bit shift=" + std::to_string(shift) + " code=" + std::to_string(lumaCode);
                    CheckCondition(
                        label.c_str(),
                        FImageSampler::SamplePixel(image, 0, 0, display, EBayerPattern::RGGB, sample)
                        && sample.MaxValue == maximum && sample.Values[0] == lumaCode
                        && RgbNear(sample.SourceRgb, expected, expected, expected));
                }
            }
        }
    }

    void TestRgb16SourceAlignment()
    {
        FImageData image;
        image.SetSize(1, 1);
        image.SetFormat(EImageFormat::RGB16);
        image.SetSampleLayout(kRawEffectiveBits, kRawHighAlignmentShift);
        image.AllocatePixelData(kRgbChannelCount * kRawWordBytes);
        const std::array<int32_t, kRgbChannelCount> codes = {
            kRawRedLevel, kRawGreenLevel, kRawBlueLevel
        };
        for (int32_t channel = 0; channel < kRgbChannelCount; ++channel)
        {
            StoreLittleEndianWord(image.GetPixelData() + channel * kRawWordBytes,
                                  codes[channel], kRawHighAlignmentShift);
        }

        FPixelSample sample;
        FDisplaySettings display;
        const bool bSampled = FImageSampler::SamplePixel(
            image, 0, 0, display, EBayerPattern::RGGB, sample);
        CheckCondition(
            u8"RGB16 高位对齐恢复有效整数读数",
            bSampled && sample.MaxValue == kRawMaximum
            && sample.Values[0] == kRawRedLevel && sample.Values[1] == kRawGreenLevel
            && sample.Values[2] == kRawBlueLevel);
        const float r = static_cast<float>(kRawRedLevel) / kRawMaximum;
        const float g = static_cast<float>(kRawGreenLevel) / kRawMaximum;
        const float b = static_cast<float>(kRawBlueLevel) / kRawMaximum;
        CheckCondition(
            u8"RGB16 源 RGB 和预览按有效位深归一化",
            bSampled && RgbNear(sample.SourceRgb, r, g, b) && RgbNear(sample.Rgb, r, g, b));
    }

    void TestProbeTable()
    {
        constexpr EBayerPattern kPattern = EBayerPattern::RGGB;
        constexpr uint8_t kChromaCenter = 1 << (kBitsPerByte - 1);
        constexpr uint8_t kYuvCodes[] = {
            kLimitedBlack8, kLimitedBlack8, kLimitedBlack8, kLimitedBlack8, kChromaCenter, kChromaCenter + 1 };
        constexpr uint8_t kRgbaCodes[] = { kRedLevel, kGreenLevel, kBlueLevel, kByteMaximum };

        FImageData nv12, nv21, p010, rgba, packed, bayer;
        for (FImageData* image : { &nv12, &nv21 })
        {
            image->SetSize(kNeutralYuvWidth, kNeutralYuvHeight);
            image->SetFormat(image == &nv12 ? EImageFormat::NV12 : EImageFormat::NV21);
            image->SetPixelData(kYuvCodes, sizeof(kYuvCodes));
        }
        MakeNeutralYuv16(p010, EImageFormat::P010,
                         kRawEffectiveBits, kRawHighAlignmentShift, kP010HighlightLuma);
        rgba.SetSize(1, 1);
        rgba.SetFormat(EImageFormat::RGBA8);
        rgba.SetPixelData(kRgbaCodes, sizeof(kRgbaCodes));
        packed.SetSize(1, 1);
        packed.SetFormat(EImageFormat::RGB10A2);
        packed.SetPixelData(kRgb10A2FirstPixelBytes.data(), kRgb10A2FirstPixelBytes.size());
        MakeConstantColorBayer(bayer, kPattern);

        const auto language = FLocalization::GetLanguage();
        FLocalization::SetLanguage(FLocalization::ELanguage::English);
        FProbeTable table;
        std::string tsv;
        const FDisplaySettings mainDisplay;
        FDisplaySettings compareDisplay;
        const auto build = [&](const FImageData& Main, const FImageData& Compare,
                               EBayerPattern ComparePattern = EBayerPattern::RGGB, int32_t X = 0) {
            FPixelSample a, b;
            CheckCondition(u8"探针取样",
                FImageSampler::SamplePixel(Main, X, 0, mainDisplay, kPattern, a)
                && FImageSampler::SamplePixel(Compare, X, 0, compareDisplay, ComparePattern, b));
            table.Build({ a, FImageFormatDesc::Get(Main.GetFormat()), mainDisplay, kPattern },
                        { b, FImageFormatDesc::Get(Compare.GetFormat()), compareDisplay, ComparePattern });
            tsv.clear();
            table.AppendTsv(tsv);
        };
        const auto noDelta = [&] {
            return table.bHasUnpairedChannels && std::all_of(table.Rows.begin(), table.Rows.end(),
                [](const auto& Row) { return Row[FProbeTable::Difference] == "-"; });
        };
        build(nv12, rgba);
        CheckCondition(u8"NV12 与 RGBA8 分行保留全部原始分量",
            noDelta() && tsv.find(u8"Y Limited 8-bit [0–255]\t16\t-\t-\r\n") != std::string::npos
            && tsv.find(u8"R 8-bit [0–255]\t-\t100\t-\r\n") != std::string::npos
            && tsv.find(u8"A 8-bit [0–255]\t-\t255\t-\r\n") != std::string::npos);

        FPixelSample valid, missing;
        CheckCondition(u8"非重叠区仅大图能取样",
            FImageSampler::SamplePixel(nv12, 1, 1, mainDisplay, kPattern, valid) &&
            !FImageSampler::SamplePixel(rgba, 1, 1, compareDisplay, kPattern, missing));
        const FProbeTable::FSource source{valid, FImageFormatDesc::Get(nv12.GetFormat()), mainDisplay, kPattern};
        for (const auto side : { FProbeTable::MainValue, FProbeTable::CompareValue })
        {
            const bool main = side == FProbeTable::MainValue;
            table.BuildPartial(source, side, main ? "large" : "small", main ? "small" : "large");
            tsv.clear();
            table.AppendTsv(tsv);
            CheckCondition(u8"互换大小图后保留文件身份和有效码值，越界侧不计算差值",
                tsv.find(main ? "File\tlarge\tsmall\t-\r\n" : "File\tsmall\tlarge\t-\r\n") != std::string::npos &&
                tsv.find(main ? u8"Y Limited 8-bit [0–255]\t16\t-\t-\r\n" :
                                u8"Y Limited 8-bit [0–255]\t-\t16\t-\r\n") != std::string::npos &&
                table.Rows.back()[main ? FProbeTable::CompareValue : FProbeTable::MainValue] == "Out of bounds" &&
                std::all_of(table.Rows.begin(), table.Rows.end(),
                    [](const auto& Row) { return Row[FProbeTable::Difference] == "-"; }));
        }
        build(p010, nv12);
        CheckCondition(u8"P010 与 NV12 同名分量量程不同",
            noDelta() && tsv.find(u8"Y Limited 10-bit [0–1023]\t800\t-\t-\r\n") != std::string::npos
            && tsv.find(u8"Y Limited 8-bit [0–255]\t-\t16\t-\r\n") != std::string::npos);
        build(bayer, bayer, EBayerPattern::BGGR, 1);
        CheckCondition(u8"不同 CFA 的绿色通道不可直接相减",
            noDelta() && tsv.find("RGGB G") != std::string::npos && tsv.find("BGGR G") != std::string::npos);
        build(packed, rgba);
        CheckCondition(u8"RGB10_A2 与 RGBA8 分别保留 Alpha 量程",
            noDelta() && tsv.find(u8"A 2-bit [0–3]\t2\t-\t-\r\n") != std::string::npos
            && tsv.find(u8"A 8-bit [0–255]\t-\t255\t-\r\n") != std::string::npos);
        compareDisplay.ColorRange = EColorRange::Full;
        build(nv12, nv21);
        CheckCondition(u8"Full 与 Limited 不直接相减", noDelta());
        compareDisplay.ColorRange = mainDisplay.ColorRange;
        compareDisplay.ExposureStops = kChangedExposureStops;
        FLocalization::SetLanguage(FLocalization::ELanguage::SimplifiedChinese);
        build(nv12, nv21);
        CheckCondition(u8"NV12 与 NV21 按逻辑分量相减且不受曝光影响",
            !table.bHasUnpairedChannels && tsv.find(u8"分量\t主图\t对比图\t差值\r\n") == 0
            && tsv.find(u8"Y Limited 8 位 [0–255]\t16\t16\t0\r\n") != std::string::npos
            && tsv.find(u8"U Limited 8 位 [0–255]\t128\t129\t-1\r\n") != std::string::npos
            && tsv.find(u8"V Limited 8 位 [0–255]\t129\t128\t+1\r\n") != std::string::npos);
        FLocalization::SetLanguage(language);
    }

    void TestDifferenceInputs()
    {
        FDisplaySettings before;
        const auto checkChange = [&](const char* Label, auto Change, bool Expected = true) {
            FDisplaySettings after = before;
            Change(after);
            CheckCondition(Label, FImageCompare::ConversionChanged(before, after) == Expected);
        };
        checkChange(u8"矩阵影响差值", [](auto& D) { D.ColorSpace = EColorSpace::BT709; });
        checkChange(u8"量化范围影响差值", [](auto& D) { D.ColorRange = EColorRange::Full; });
        checkChange(u8"传输函数影响差值", [](auto& D) { D.Transfer = EColorTransfer::PQ; });
        checkChange(u8"曝光影响差值", [](auto& D) { D.ExposureStops = kChangedExposureStops; });
        checkChange(u8"通道隔离不影响差值", [](auto& D) { D.ChannelView = EChannelView::Channel1; }, false);
        checkChange(u8"SDR 忽略 HDR 映射偏好", [](auto& D) { D.ToneMap = EToneMapOperator::ACES; }, false);
        before.Transfer = EColorTransfer::PQ;
        checkChange(u8"PQ 色调映射影响差值", [](auto& D) { D.ToneMap = EToneMapOperator::ACES; });
        before = FDisplaySettings();
        checkChange(u8"启用 RAW 校正影响差值", [](auto& D) { D.Raw.bEnabled = true; });
        checkChange(u8"未启用的白平衡不影响差值", [](auto& D) { D.Raw.WhiteBalance[0] = kQuadRedGain; }, false);
        before.Raw.bEnabled = true;
        checkChange(u8"RAW 白平衡影响差值", [](auto& D) { D.Raw.WhiteBalance[0] = kQuadRedGain; });
        checkChange(u8"RAW 黑电平影响差值", [](auto& D) { D.Raw.BlackLevel = kQuadBlackLevels; });
        checkChange(u8"RAW 矩阵影响差值", [](auto& D) { D.Raw.Ccm[1] = 1.0f; });
        checkChange(u8"RAW 参数来源不影响差值", [](auto& D) { D.Raw.bConfigured = true; }, false);

        // 同一组 NV12 码值在 Limited 下是黑色，在 Full 下与黑图逐通道相差 16。
        constexpr uint8_t kNeutral = 1 << (kBitsPerByte - 1);
        constexpr uint8_t kYuvBlack[] = {
            kLimitedBlack8, kLimitedBlack8, kLimitedBlack8, kLimitedBlack8, kNeutral, kNeutral };
        constexpr uint8_t kRgbBlack[kNeutralYuvLumaCount * kRgbChannelCount] = {};
        FImageData yuv, rgb;
        yuv.SetSize(kNeutralYuvWidth, kNeutralYuvHeight);
        yuv.SetFormat(EImageFormat::NV12);
        yuv.SetPixelData(kYuvBlack, sizeof(kYuvBlack));
        rgb.SetSize(kNeutralYuvWidth, kNeutralYuvHeight);
        rgb.SetFormat(EImageFormat::RGB8);
        rgb.SetPixelData(kRgbBlack, sizeof(kRgbBlack));
        FDisplaySettings display;
        FCompareStats limitedStats, fullStats, amplifiedStats;
        const auto diff = [&](float Gain, FCompareStats& OutStats) {
            return FImageCompare::ComputeDiff(yuv, rgb, Gain, display, kDefaultBayerPattern, OutStats);
        };
        const auto limited = diff(1.0f, limitedStats);
        CheckCondition(u8"Limited 黑色与 RGB 黑色完全一致",
            limited && limitedStats.bValid && limitedStats.DiffPixelCount == 0 && limitedStats.PSNR < 0.0);
        display.ColorRange = EColorRange::Full;
        const auto full = diff(1.0f, fullStats);
        constexpr double kExpectedPsnr = 24.04840395556061; // 20 log10(255 / 16)
        constexpr double kPsnrTolerance = 1e-9;
        CheckCondition(u8"切换 Full 后统计与图像均反映新范围",
            full && fullStats.bValid && fullStats.MaxAbsDiff == kLimitedBlack8
            && fullStats.DiffPixelCount == kNeutralYuvLumaCount
            && std::fabs(fullStats.PSNR - kExpectedPsnr) < kPsnrTolerance
            && full->GetPixelData()[0] == kLimitedBlack8);
        constexpr int32_t kGain = 4;
        const auto amplified = diff(kGain, amplifiedStats);
        CheckCondition(u8"仅改变增益时放大差值图并保留 PSNR 等统计",
            amplified && amplifiedStats.bValid && amplified->GetPixelData()[0] == kLimitedBlack8 * kGain
            && amplifiedStats.PSNR == fullStats.PSNR && amplifiedStats.MaxAbsDiff == fullStats.MaxAbsDiff
            && amplifiedStats.MeanAbsDiff == fullStats.MeanAbsDiff
            && amplifiedStats.DiffPixelCount == fullStats.DiffPixelCount);
    }

    void TestRgb10A2Sampling()
    {
        FImageData image;
        image.SetSize(kTestWidth, kRgb10A2TestHeight);
        image.SetFormat(EImageFormat::RGB10A2);
        image.SetStride(kRgb10A2Stride);
        image.AllocatePixelData(
            static_cast<size_t>(kRgb10A2Stride) *
            kRgb10A2TestHeight);

        uint8_t* data = image.GetPixelData();
        std::fill(
            data,
            data + image.GetPixelDataSize(),
            0);
        std::copy(
            kRgb10A2FirstPixelBytes.begin(),
            kRgb10A2FirstPixelBytes.end(),
            data);

        const int32_t activeRowBytes =
            kTestWidth * kRgb10A2BytesPerPixel;
        std::fill(
            data + activeRowBytes,
            data + kRgb10A2Stride,
            kPaddingSentinel);
        std::copy(
            kRgb10A2SecondPixelBytes.begin(),
            kRgb10A2SecondPixelBytes.end(),
            data + kRgb10A2Stride);

        FDisplaySettings display;
        FPixelSample first;
        const bool bSampledFirst =
            FImageSampler::SamplePixel(
                image,
                0,
                0,
                display,
                EBayerPattern::RGGB,
                first);

        CheckCondition(
            "RGB10_A2 原始 RGBA 解包",
            bSampledFirst &&
            first.Count == FPixelSample::ComponentCapacity &&
            first.Values[0] == kRgb10A2FirstR &&
            first.Values[1] == kRgb10A2FirstG &&
            first.Values[2] == kRgb10A2FirstB &&
            first.Values[kAlphaChannelIndex] == kRgb10A2FirstA);
        CheckCondition(
            "RGB10_A2 分量满量程",
            bSampledFirst &&
            first.MaxValue == kRgb10A2RgbMaximum &&
            first.GetComponentMaxValue(0) == kRgb10A2RgbMaximum &&
            first.GetComponentMaxValue(1) == kRgb10A2RgbMaximum &&
            first.GetComponentMaxValue(2) == kRgb10A2RgbMaximum &&
            first.GetComponentMaxValue(kAlphaChannelIndex) ==
                kRgb10A2AlphaMaximum);
        CheckCondition(
            u8"RGB10_A2 源 RGB 使用 10bit 满量程",
            bSampledFirst && RgbNear(first.SourceRgb,
                static_cast<float>(kRgb10A2FirstR) / kRgb10A2RgbMaximum,
                static_cast<float>(kRgb10A2FirstG) / kRgb10A2RgbMaximum,
                static_cast<float>(kRgb10A2FirstB) / kRgb10A2RgbMaximum));

        FPixelSample secondRow;
        const bool bSampledSecondRow =
            FImageSampler::SamplePixel(
                image,
                0,
                1,
                display,
                EBayerPattern::RGGB,
                secondRow);
        CheckCondition(
            "RGB10_A2 采样遵守 stride padding",
            bSampledSecondRow &&
            secondRow.Values[0] == kRgb10A2RgbMaximum &&
            secondRow.Values[1] == 0 &&
            secondRow.Values[2] == 0 &&
            secondRow.Values[kAlphaChannelIndex] ==
                kRgb10A2AlphaMaximum);
        CheckCondition(
            u8"RGB10_A2 不同 alpha 不改变 RGB 满量程",
            bSampledSecondRow && secondRow.MaxValue == kRgb10A2RgbMaximum
            && RgbNear(secondRow.SourceRgb, 1.0f, 0.0f, 0.0f));

        std::vector<uint8_t> rgb;
        const bool bConverted =
            FImageSampler::ConvertToRgb8(
                image,
                display,
                EBayerPattern::RGGB,
                rgb);
        CheckCondition("RGB10_A2 转 RGB8 成功", bConverted);

        if (bConverted)
        {
            CheckRgb(
                "RGB10_A2 10bit 归一化",
                rgb,
                0,
                0,
                kRgb10A2FirstRgb8R,
                kRgb10A2FirstRgb8G,
                kRgb10A2FirstRgb8B);
            CheckRgb(
                "RGB10_A2 padding 后首像素",
                rgb,
                0,
                1,
                kRgb10A2SecondRgb8R,
                0,
                0);
        }
    }
}

int main()
{
    std::printf("=== Bayer 双线性去马赛克 ===\n");

    TestPattern(EBayerPattern::RGGB, "RGGB");
    TestPattern(EBayerPattern::BGGR, "BGGR");
    TestPattern(EBayerPattern::GRBG, "GRBG");
    TestPattern(EBayerPattern::GBRG, "GBRG");
    TestQuadBayer();
    TestBayer16AlignmentEquivalence();

    std::printf("\n=== RGB10_A2 packed 采样 ===\n");
    TestRgb10A2Sampling();

    std::printf(u8"\n=== 平铺取样与差值统计 ===\n");
    TestProbeTable();
    TestDifferenceInputs();

    std::printf(u8"\n=== 源 RGB 码值与有效位深 ===\n");
    TestP010SourceRgbBeforeDisplay();
    TestConfigurableYuvSourceBitDepth();
    TestRgb16SourceAlignment();

    std::printf("\n%s\n", gFailures == 0 ? "全部通过" : "存在失败");

    return gFailures == 0 ? 0 : 1;
}
