#include "Image/FCodeHistogram.h"
#include "Image/FSourceHistogram.h"

#include <chrono>
#include <cstdio>
#include <limits>
#include <numeric>
#include <thread>

namespace
{
    int32_t gFailures = 0;
    constexpr int32_t kTenBitDepth = 10;

    void Check(const char* Label, bool bCondition)
    {
        std::printf("[%s] %s\n", bCondition ? "OK" : "FAIL", Label);
        if (!bCondition)
        {
            ++gFailures;
        }
    }

    void TestBitDepthAndPrecision()
    {
        struct FBitDepthCase { int32_t Depth; int32_t MaxCode; };
        const FBitDepthCase kCases[] = {
            { 8, 255 }, { 10, 1023 }, { 12, 4095 }, { 14, 16383 }, { 16, 65535 }
        };
        FCodeHistogram histogram;

        for (const auto& test : kCases)
        {
            std::printf("\nBit depth: %d\n", test.Depth);
            const bool bReset = histogram.Reset(test.Depth);
            Check(u8"支持的有效位深能初始化", bReset);
            if (!bReset)
            {
                continue;
            }

            Check(u8"桶数与最大码值符合实际位深",
                histogram.GetBitDepth() == test.Depth && histogram.GetMaxCode() == test.MaxCode
                && histogram.GetBins().size() == static_cast<std::size_t>(test.MaxCode + 1));
            histogram.Add(0.0f);
            histogram.Add(1.0f);
            // 10bit 相邻码值与 16bit 低位码值均不能先量化成 8bit，否则会合并到黑场。
            histogram.Add(1.0f / test.MaxCode);
            histogram.Add(2.0f / test.MaxCode);
            const auto& bins = histogram.GetBins();
            Check(u8"端点与低位相邻码值分别入桶",
                bins.front() == 1 && bins[1] == 1 && bins[2] == 1 && bins.back() == 1);
        }
    }

    void TestRangeAndReset()
    {
        const int32_t kEndpointDepths[] = {
            FCodeHistogram::kMinimumBitDepth, FCodeHistogram::kMaximumBitDepth
        };
        const float kRoundoff = std::numeric_limits<float>::epsilon();
        const float kInvalidValues[] = {
            std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity()
        };
        constexpr int64_t kInvalidValueCount = sizeof(kInvalidValues) / sizeof(kInvalidValues[0]);
        FCodeHistogram histogram;

        for (int32_t depth : kEndpointDepths)
        {
            histogram.Reset(depth);
            histogram.Add(-kRoundoff);
            histogram.Add(1.0f + kRoundoff);
            const float oneCode = 1.0f / histogram.GetMaxCode();
            histogram.Add(-oneCode);
            histogram.Add(1.0f + oneCode);
            for (float value : kInvalidValues)
            {
                histogram.Add(value);
            }

            const auto& bins = histogram.GetBins();
            Check(u8"浮点微误差舍入到合法端点，真正越界不堆入首尾桶",
                bins.front() == 1 && bins.back() == 1
                && std::accumulate(bins.begin(), bins.end(), int64_t{0}) == 2
                && histogram.GetBelowRangeCount() == 1 && histogram.GetAboveRangeCount() == 1);
            Check(u8"NaN 与正负 Inf 单独计数", histogram.GetInvalidCount() == kInvalidValueCount);
        }

        histogram.Clear();
        histogram.Add(1.0f);
        const auto emptyRange = histogram.GetCodeRange(0, 1);
        Check(u8"Clear 清空桶、位深和计数，空状态操作安全",
            histogram.GetBins().empty() && histogram.GetBitDepth() == 0 && histogram.GetMaxCode() == 0
            && histogram.GetBelowRangeCount() == 0 && histogram.GetAboveRangeCount() == 0
            && histogram.GetInvalidCount() == 0 && histogram.BuildPlotBins(1).empty()
            && emptyRange.Last < emptyRange.First);

        const int32_t kInvalidDepths[] = {
            FCodeHistogram::kMinimumBitDepth - 1, FCodeHistogram::kMaximumBitDepth + 1
        };
        for (int32_t depth : kInvalidDepths)
        {
            histogram.Reset(kTenBitDepth);
            histogram.Add(1.0f);
            histogram.Add(-1.0f);
            histogram.Add(kInvalidValues[0]);
            Check(u8"无效位深拒绝并清除此前状态",
                !histogram.Reset(depth) && histogram.GetBins().empty() && histogram.GetBitDepth() == 0
                && histogram.GetMaxCode() == 0 && histogram.GetBelowRangeCount() == 0
                && histogram.GetAboveRangeCount() == 0 && histogram.GetInvalidCount() == 0);
        }
    }

    void TestPlotAggregation()
    {
        constexpr int32_t kLastBinExtraSamples = 7;
        const int32_t kPlotCounts[] = { 3, 257 };
        FCodeHistogram histogram;
        histogram.Reset(kTenBitDepth);
        for (int32_t code = 0; code <= histogram.GetMaxCode(); ++code)
        {
            histogram.Add(static_cast<float>(code) / histogram.GetMaxCode());
        }
        for (int32_t index = 0; index < kLastBinExtraSamples; ++index)
        {
            histogram.Add(1.0f);
        }

        const float expectedTotal = static_cast<float>(histogram.GetMaxCode() + 1 + kLastBinExtraSamples);
        for (int32_t plotCount : kPlotCounts)
        {
            const auto plot = histogram.BuildPlotBins(plotCount);
            int32_t nextCode = 0;
            bool bCoversEveryCode = plot.size() == static_cast<std::size_t>(plotCount);
            for (int32_t index = 0; index < static_cast<int32_t>(plot.size()); ++index)
            {
                const auto range = histogram.GetCodeRange(index, plotCount);
                const float expectedCount = static_cast<float>(range.Last - range.First + 1
                    + (range.Last == histogram.GetMaxCode() ? kLastBinExtraSamples : 0));
                bCoversEveryCode = bCoversEveryCode && range.First == nextCode
                    && range.Last >= range.First && plot[index] == expectedCount;
                nextCode = range.Last + 1;
            }

            Check(u8"非整除绘图区间连续覆盖全部码值并保留最末桶尖峰",
                bCoversEveryCode && nextCode == histogram.GetMaxCode() + 1);
            Check(u8"聚合前后计数守恒",
                std::accumulate(plot.begin(), plot.end(), 0.0f) == expectedTotal);
        }

        const auto singleColumn = histogram.BuildPlotBins(0);
        const auto fullResolution = histogram.BuildPlotBins(std::numeric_limits<int32_t>::max());
        Check(u8"绘图列数下限为一列，上限为实际桶数",
            singleColumn.size() == 1 && singleColumn.front() == expectedTotal
            && std::equal(fullResolution.begin(), fullResolution.end(),
                histogram.GetBins().begin(), histogram.GetBins().end()));
        const auto invalidCount = histogram.GetCodeRange(0, 0);
        const auto invalidIndex = histogram.GetCodeRange(1, 1);
        Check(u8"非法绘图区间返回空范围",
            invalidCount.Last < invalidCount.First && invalidIndex.Last < invalidIndex.First);
    }
    constexpr int32_t kWidth = 1920;
    constexpr int32_t kHeight = 1080;
    constexpr int32_t kPixelCount = kWidth * kHeight;
    constexpr uint8_t kWhite = std::numeric_limits<uint8_t>::max();
    constexpr double kPreviewTolerance = 0.01;
    constexpr auto kTimeout = std::chrono::seconds(30);
    constexpr auto kPollInterval = std::chrono::milliseconds(1);

    enum class EPattern { Checkerboard, Horizontal, Vertical, Blocks };

    std::shared_ptr<FImageData> MakePattern(EPattern Pattern, int32_t Shift)
    {
        constexpr int32_t kBlockSize = 2;
        auto image = std::make_shared<FImageData>();
        image->SetFormat(EImageFormat::Grayscale8);
        image->SetSize(kWidth, kHeight);
        image->AllocatePixelData(kPixelCount);
        auto* data = image->GetPixelData();
        for (int32_t y = 0; y < kHeight; ++y)
        {
            for (int32_t x = 0; x < kWidth; ++x)
            {
                int32_t phase = 0;
                switch (Pattern)
                {
                case EPattern::Checkerboard: phase = x + y + Shift; break;
                case EPattern::Horizontal: phase = y + Shift; break;
                case EPattern::Vertical: phase = x + Shift; break;
                case EPattern::Blocks: phase = (x + Shift) / kBlockSize + y / kBlockSize; break;
                }
                data[y * kWidth + x] = phase % 2 ? kWhite : 0;
            }
        }
        return image;
    }

    void TestPeriodicPatterns()
    {
        const std::atomic<bool> cancel{false};
        for (auto pattern : {EPattern::Checkerboard, EPattern::Horizontal, EPattern::Vertical, EPattern::Blocks})
        {
            for (int32_t shift : {0, 1})
            {
                const FSourceHistogramInput input(MakePattern(pattern, shift), {}, kDefaultBayerPattern);
                const auto preview = input.Compute(true, cancel);
                const auto& bins = preview.Red.GetBins();
                Check(u8"棋盘、条纹与周期为 4 的色块平移前后预览黑白比例误差不超过一个百分点",
                    preview.IsPreview() && preview.SampleCount == FSourceHistogramInput::kPreviewSamples
                    && bins.front() + bins.back() == preview.SampleCount
                    && std::abs(static_cast<double>(bins.front()) / static_cast<double>(preview.SampleCount) - 0.5)
                        <= kPreviewTolerance);
                if (pattern == EPattern::Checkerboard && shift == 0)
                {
                    Check(u8"相同输入重复预览使用相同采样位置",
                        input.Compute(true, cancel).Red.GetBins() == bins);
                    const auto exact = input.Compute(false, cancel);
                    Check(u8"1920×1080 单像素棋盘全量统计黑白各 1036800 点",
                        !exact.IsPreview() && exact.SampleCount == kPixelCount
                        && exact.Red.GetBins().front() == kPixelCount / 2
                        && exact.Red.GetBins().back() == kPixelCount / 2
                        && exact.Red.GetBins() == exact.Luma.GetBins());
                }
            }
        }

        // 纯色 8K 图能把一个桶累加到超过单精度整数上限。
        constexpr int64_t kBeyondFloatPrecision = (int64_t{1} << std::numeric_limits<float>::digits) + 1;
        FCodeHistogram large;
        large.Reset(FCodeHistogram::kMinimumBitDepth);
        for (int64_t i = 0; i < kBeyondFloatPrecision; ++i) { large.Add(1.0f); }
        Check(u8"超过单精度整数上限时单桶仍能精确计数", large.GetBins().back() == kBeyondFloatPrecision);
    }

    void TestInputChanges()
    {
        constexpr int32_t kTileSize = 2;
        constexpr int32_t kNv12Bytes = kTileSize * kTileSize + 2;
        auto yuv = std::make_shared<FImageData>();
        yuv->SetFormat(EImageFormat::NV12);
        yuv->SetSize(kTileSize, kTileSize);
        yuv->AllocatePixelData(kNv12Bytes);
        const FSourceHistogramInput source(yuv, {}, kDefaultBayerPattern);
        FDisplaySettings display;
        display.ColorRange = EColorRange::Full;
        Check(u8"切换 YUV 范围使旧直方图失效", !source.HasSameSource({yuv, display, kDefaultBayerPattern}));
        display = {};
        display.ColorSpace = EColorSpace::BT709;
        Check(u8"切换 YUV 矩阵使旧直方图失效", !source.HasSameSource({yuv, display, kDefaultBayerPattern}));

        auto raw = std::make_shared<FImageData>();
        raw->SetFormat(EImageFormat::Bayer8);
        raw->SetSize(kTileSize, kTileSize);
        raw->AllocatePixelData(kTileSize * kTileSize);
        display = {};
        display.Raw.bEnabled = true;
        const FSourceHistogramInput bayer(raw, display, EBayerPattern::RGGB);
        display.Raw.bEncodeSrgb = false;
        Check(u8"RAW 输出编码变化无需重算源直方图", bayer.HasSameSource({raw, display, EBayerPattern::RGGB}));
        Check(u8"切换 CFA 使旧直方图失效", !bayer.HasSameSource({raw, display, EBayerPattern::BGGR}));
        display.Raw.WhiteBalance[0] = 2;
        Check(u8"修改 RAW 校正使旧直方图失效", !bayer.HasSameSource({raw, display, EBayerPattern::RGGB}));
    }

    void TestAsyncReplacement()
    {
        FSourceHistogramTask task;
        const auto source = MakePattern(EPattern::Checkerboard, 0);
        task.SetInput({source, {}, kDefaultBayerPattern});
        const auto deadline = std::chrono::steady_clock::now() + kTimeout;
        while (!task.HasFailed() && !task.GetResult().IsPreview() && std::chrono::steady_clock::now() < deadline)
        {
            task.Poll(true);
            std::this_thread::sleep_for(kPollInterval);
        }
        Check(u8"异步大图先发布预览", task.GetResult().IsPreview());
        FDisplaySettings display;
        display.ExposureStops = 1;
        task.SetInput({source, display, kDefaultBayerPattern});
        Check(u8"曝光变化保持预览和在途精确统计", task.GetResult().IsPreview());

        // 全量统计仍在途或已完成未领取，替换后都不能发布旧结果。
        auto single = std::make_shared<FImageData>();
        single->SetFormat(EImageFormat::Grayscale8);
        single->SetSize(1, 1);
        single->SetPixelData(&kWhite, 1);
        task.SetInput({single, {}, kDefaultBayerPattern});
        Check(u8"切图立即移除旧结果", task.GetResult().SampleCount == 0);
        while (!task.HasFailed() && !task.GetResult().SampleCount && std::chrono::steady_clock::now() < deadline)
        {
            task.Poll(true);
            std::this_thread::sleep_for(kPollInterval);
        }
        Check(u8"旧图统计不能覆盖新图单像素全量结果",
            task.GetResult().SampleCount == 1 && task.GetResult().Red.GetBins().back() == 1);
        task.SetInput({});
        Check(u8"关闭后清空快照与计数", !task.HasImage() && task.GetResult().SampleCount == 0);
    }
}

int main()
{
    TestBitDepthAndPrecision();
    TestRangeAndReset();
    TestPlotAggregation();
    TestPeriodicPatterns();
    TestInputChanges();
    TestAsyncReplacement();
    std::printf("\nCode histogram failures: %d\n", gFailures);
    return gFailures == 0 ? 0 : 1;
}
