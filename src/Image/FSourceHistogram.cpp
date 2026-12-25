#include "FSourceHistogram.h"

#include "FImageFormatDesc.h"
#include "FImageLimits.h"
#include "Util.h"

#include <algorithm>
#include <exception>
#include <iterator>
#include <random>
#include <utility>

namespace
{
    constexpr int64_t kCancellationInterval = 1024;
    constexpr const char* kHistogramTag = "Histogram";
    constexpr std::chrono::milliseconds kSlowPassThreshold{16};
    constexpr std::chrono::seconds kTimingLogInterval{1};
}

FSourceHistogramInput::FSourceHistogramInput(
    std::shared_ptr<const FImageData> InImage,
    const FDisplaySettings& Display,
    EBayerPattern BayerPattern)
{
    if (!InImage || !InImage->IsValid() ||
        !FImageLimits::AreDimensionsSupported(InImage->GetWidth(), InImage->GetHeight()))
    {
        return;
    }

    const auto depth = InImage->GetSourceBitDepth();
    if (depth < FCodeHistogram::kMinimumBitDepth || depth > FCodeHistogram::kMaximumBitDepth)
    {
        // MakeContext 按有效位深移位生成满量程，必须先验证范围。
        LOGW(kHistogramTag, "Unsupported source bit depth: %d", depth);
        return;
    }
    Image = std::move(InImage);
    Context = FImageSampler::MakeContext(*Image, Display, BayerPattern);
    Context.bSourceOnly = true;

    // YUV 用矩阵系数恢复 Y'，Bayer 使用校正后的线性 RGB 和 BT.709 亮度系数。
    const auto model = FImageFormatDesc::Get(Image->GetFormat()).ColorModel;
    if (model == EColorModel::YUV)
    {
        FColorTransform::GetLumaCoefficients(Display.ColorSpace, LumaCoefficients[0], LumaCoefficients[2]);
        LumaCoefficients[1] = 1.0f - LumaCoefficients[0] - LumaCoefficients[2];
    }
    else
    {
        FColorTransform::GetPrimariesLumaCoef(
            model == EColorModel::Bayer ? EColorPrimaries::BT709 : Display.Primaries,
            LumaCoefficients.data());
    }
}

bool FSourceHistogramInput::HasSameSource(const FSourceHistogramInput& Other) const
{
    if (Image != Other.Image || LumaCoefficients != Other.LumaCoefficients)
    {
        return false;
    }
    if (!Image)
    {
        return true;
    }

    // SourceRgb 在曝光、色调映射、输出编码之前取得。拖动这些参数时不能反复取消全量统计。
    const auto& other = Other.Context;
    const auto model = FImageFormatDesc::Get(Image->GetFormat()).ColorModel;
    if (model == EColorModel::YUV)
    {
        return std::equal(std::begin(Context.YuvMatrix), std::end(Context.YuvMatrix), other.YuvMatrix)
            && std::equal(std::begin(Context.YuvOffset), std::end(Context.YuvOffset), other.YuvOffset);
    }
    if (model == EColorModel::Bayer)
    {
        return Context.BayerPattern == other.BayerPattern && Context.Raw.bEnabled == other.Raw.bEnabled
            && Context.Raw.BlackLevel == other.Raw.BlackLevel && Context.Raw.Scale == other.Raw.Scale
            && Context.Raw.WhiteBalance == other.Raw.WhiteBalance && Context.Raw.Matrix == other.Raw.Matrix;
    }
    return true;
}

FSourceHistogram FSourceHistogramInput::Compute(bool bPreview, const std::atomic<bool>& Cancel) const
{
    FSourceHistogram result;
    if (!Image || Cancel.load(std::memory_order_relaxed))
    {
        return {};
    }

    const int32_t depth = Image->GetSourceBitDepth();
    if (!result.Red.Reset(depth))
    {
        return {};
    }
    result.Green.Reset(depth);
    result.Blue.Reset(depth);
    result.Luma.Reset(depth);

    const int32_t width = Image->GetWidth();
    const int64_t total = static_cast<int64_t>(width) * Image->GetHeight();
    const int64_t count = bPreview ? std::min(total, kPreviewSamples) : total;
    // 将整帧按像素顺序分成等长的连续区间，每段独立取一个位置。
    // 在整数除法前加入偏移，非整除的边缘像素也具有相同入样概率。固定种子使平移前后可复现。
    std::mt19937 random;
    std::uniform_int_distribution<int64_t> offset(0, total - 1);
    FPixelSample sample;
    for (int64_t i = 0; i < count; ++i)
    {
        if (i % kCancellationInterval == 0 && Cancel.load(std::memory_order_relaxed))
        {
            return {};
        }
        const int64_t pixel = count == total ? i : (i * total + offset(random)) / count;
        const int32_t x = static_cast<int32_t>(pixel % width);
        const int32_t y = static_cast<int32_t>(pixel / width);
        if (!FImageSampler::SamplePixel(*Image, x, y, Context, sample))
        {
            // 不得将缺少部分像素的统计标成全量。
            return {};
        }
        result.Red.Add(sample.SourceRgb[0]);
        result.Green.Add(sample.SourceRgb[1]);
        result.Blue.Add(sample.SourceRgb[2]);
        result.Luma.Add(LumaCoefficients[0] * sample.SourceRgb[0]
            + LumaCoefficients[1] * sample.SourceRgb[1]
            + LumaCoefficients[2] * sample.SourceRgb[2]);
    }
    result.SampleCount = count;
    result.PixelCount = total;
    return result;
}

FSourceHistogramTask::~FSourceHistogramTask()
{
    // 工作线程仅借用取消标志，必须在它销毁前收回任务。
    Cancel.store(true);
    if (Future.valid())
    {
        Future.wait();
    }
}

void FSourceHistogramTask::SetInput(FSourceHistogramInput InInput)
{
    if (Input.HasSameSource(InInput) && !bFailed)
    {
        return;
    }
    // 此处不能直接覆盖 future，std::async 析构时会阻塞主线程等待旧任务。
    Cancel.store(true);
    Input = std::move(InInput);
    Result = {};
    bPending = Input.HasImage();
    bFailed = false;
}

void FSourceHistogramTask::Poll(bool bVisible)
{
    using namespace std::chrono;
    try
    {
        if (Future.valid())
        {
            if (Future.wait_for(milliseconds::zero()) != std::future_status::ready)
            {
                return;
            }

            auto pass = Future.get();
            // 计算结束后、主线程领取前也可能切过图。旧任务已收回后才可复用取消标志。
            if (!Cancel.load())
            {
                bFailed = pass.Histogram.SampleCount == 0;
                if (bFailed)
                {
                    LOGW(kHistogramTag, "%s", "Cannot sample the requested source");
                    return;
                }
                Result = std::move(pass.Histogram);
                bPending = Result.IsPreview();
                const auto now = steady_clock::now();
                if (pass.Duration >= kSlowPassThreshold && now - LastTimingLog >= kTimingLogInterval)
                {
                    LastTimingLog = now;
                    LOGD(kHistogramTag, "Source histogram: %lld/%lld pixels in %lld ms",
                        static_cast<long long>(Result.SampleCount), static_cast<long long>(Result.PixelCount),
                        static_cast<long long>(pass.Duration.count()));
                }
            }
        }

        if (bPending && bVisible)
        {
            bPending = false;
            Cancel.store(false);
            Future = std::async(std::launch::async,
                [source = Input, bPreview = !Result.IsPreview(), &cancel = Cancel]() {
                    const auto start = steady_clock::now();
                    auto data = source.Compute(bPreview, cancel);
                    return FPass{ std::move(data), duration_cast<milliseconds>(steady_clock::now() - start) };
                });
        }
    }
    catch (const std::exception& e)
    {
        if (!Cancel.load())
        {
            bFailed = true;
            LOGE(kHistogramTag, "Background histogram failed: %s", e.what());
        }
    }
}
