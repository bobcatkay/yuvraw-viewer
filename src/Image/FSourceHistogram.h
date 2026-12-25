#pragma once

#include "FCodeHistogram.h"
#include "FImageSampler.h"

#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>

/** 同一轮统计的四个源码值通道，采样预览与精确结果整组替换。 */
struct FSourceHistogram
{
    FCodeHistogram Red;
    FCodeHistogram Green;
    FCodeHistogram Blue;
    FCodeHistogram Luma;
    int64_t SampleCount = 0;
    int64_t PixelCount = 0;

    bool IsPreview() const { return SampleCount > 0 && SampleCount < PixelCount; }
};

/** 工作线程只读快照，切图和关闭文档不影响在途像素的生命周期。 */
class FSourceHistogramInput
{
public:
    static constexpr int64_t kPreviewSamples = 250000;

    FSourceHistogramInput() = default;
    FSourceHistogramInput(
        std::shared_ptr<const FImageData> InImage,
        const FDisplaySettings& Display,
        EBayerPattern BayerPattern);

    bool HasImage() const { return Image != nullptr; }
    bool HasSameSource(const FSourceHistogramInput& Other) const;
    FSourceHistogram Compute(bool bPreview, const std::atomic<bool>& Cancel) const;

private:
    std::shared_ptr<const FImageData> Image;
    FImageSampler::FSampleContext Context;
    std::array<float, 3> LumaCoefficients{};
};

/** 主线程持有，至多一个在途计算和一份最新快照。隐藏面板不启动新计算。 */
class FSourceHistogramTask
{
public:
    ~FSourceHistogramTask();

    void SetInput(FSourceHistogramInput InInput);
    void Poll(bool bVisible);

    const FSourceHistogram& GetResult() const { return Result; }
    bool HasImage() const { return Input.HasImage(); }
    bool HasFailed() const { return bFailed; }

private:
    struct FPass
    {
        FSourceHistogram Histogram;
        std::chrono::milliseconds Duration{};
    };

    FSourceHistogramInput Input;
    FSourceHistogram Result;
    bool bPending = false;
    bool bFailed = false;
    std::atomic<bool> Cancel{false};
    std::future<FPass> Future;
    std::chrono::steady_clock::time_point LastTimingLog{};
};
