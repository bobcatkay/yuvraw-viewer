#include "FImageExporter.h"

#include "FImageFormatDesc.h"
#include "FImageSampler.h"
#include "FWebpEncoder.h"
#include "Core/FLocalization.h"
#include "Util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>
#include <tuple>

// windows.h 的 min/max 宏会把下面所有 std::min/std::max 的调用点打断
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
    // 原名及 _1 到 _9999；耗尽候选时必须失败，不能返回一个已存在的文件。
    constexpr int32_t kMaxOutputPathCandidates = 10000;
    constexpr int32_t kRgbChannels = 3;

    struct FPathLess
    {
        bool operator()(const std::filesystem::path& A, const std::filesystem::path& B) const
        {
            return CompareStringOrdinal(A.c_str(), -1, B.c_str(), -1, TRUE) == CSTR_LESS_THAN;
        }
    };

    enum class EPathUse { Input, NewOutput, ReplaceOutput };
    enum class EReservation { Reserved, Conflict, Error };

    // 未写出的目标通过规范路径占位；已有文件再按卷和文件 ID 去重，保护硬链接等别名。
    struct FExportReservations
    {
        std::set<std::filesystem::path, FPathLess> Names;
        std::set<std::tuple<DWORD, DWORD, DWORD>> Files;

        EReservation Reserve(const std::filesystem::path& Path, EPathUse Use)
        {
            std::error_code ec;
            auto key = std::filesystem::absolute(Path, ec);
            if (!ec)
            {
                key = std::filesystem::weakly_canonical(key, ec);
            }
            if (ec)
            {
                LOGE("PlanOutputPaths", "Path normalization failed: %d", ec.value());
                return EReservation::Error;
            }

            if (Names.count(key))
            {
                return EReservation::Conflict;
            }

            const DWORD attrs = GetFileAttributesW(Path.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES)
            {
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
                {
                    LOGE("PlanOutputPaths", "File attributes unavailable: %lu", error);
                    return EReservation::Error;
                }
            }
            else
            {
                // 不跟随输出端的链接写入，尤其要避开指向尚不存在文件的链接。
                if (Use == EPathUse::NewOutput ||
                    (Use == EPathUse::ReplaceOutput && (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))))
                {
                    return EReservation::Conflict;
                }

                const HANDLE file = CreateFileW(Path.c_str(), 0,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE)
                {
                    LOGE("PlanOutputPaths", "Cannot open file for identity check: %lu", GetLastError());
                    return EReservation::Error;
                }
                BY_HANDLE_FILE_INFORMATION info = {};
                const BOOL ok = GetFileInformationByHandle(file, &info);
                const DWORD error = GetLastError();
                CloseHandle(file);
                if (!ok)
                {
                    LOGE("PlanOutputPaths", "File identity unavailable: %lu", error);
                    return EReservation::Error;
                }
                if (!Files.emplace(info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow).second)
                {
                    return EReservation::Conflict;
                }
            }

            Names.insert(std::move(key));
            return EReservation::Reserved;
        }
    };

    /**
     * 作用域内的 COM 初始化。GLFW 已经初始化过 COM，这里通常拿到 S_FALSE 或
     * RPC_E_CHANGED_MODE，都不算失败；只有自己成功初始化时才负责反初始化。
     */
    class FScopedCoInitialize
    {
    public:
        FScopedCoInitialize()
        {
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            bShouldUninitialize = SUCCEEDED(hr);
        }

        ~FScopedCoInitialize()
        {
            if (bShouldUninitialize)
            {
                CoUninitialize();
            }
        }

        FScopedCoInitialize(const FScopedCoInitialize&) = delete;
        FScopedCoInitialize& operator=(const FScopedCoInitialize&) = delete;

    private:
        bool bShouldUninitialize = false;
    };

    std::wstring ToWide(const std::string& Utf8)
    {
        if (Utf8.empty())
        {
            return std::wstring();
        }

        const int required = MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), nullptr, 0);

        if (required <= 0)
        {
            return std::wstring();
        }

        std::wstring wide(static_cast<size_t>(required), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), wide.data(), required);

        return wide;
    }

    bool SwapsDimensions(EExportRotation Rotation)
    {
        return Rotation == EExportRotation::Clockwise90
            || Rotation == EExportRotation::CounterClockwise90;
    }

    /** 按整像素重排 RGB8，不插值；宽高回填为旋转后的尺寸 */
    void RotateRgb8(std::vector<uint8_t>& Rgb, int32_t& Width, int32_t& Height, EExportRotation Rotation)
    {
        if (Rotation == EExportRotation::None)
        {
            return;
        }

        const int32_t rotatedWidth = SwapsDimensions(Rotation) ? Height : Width;
        std::vector<uint8_t> rotated(Rgb.size());

        for (int32_t y = 0; y < Height; ++y)
        {
            for (int32_t x = 0; x < Width; ++x)
            {
                int32_t dx = x;
                int32_t dy = y;

                switch (Rotation)
                {
                case EExportRotation::Clockwise90:
                    dx = Height - 1 - y;
                    dy = x;
                    break;
                case EExportRotation::HalfTurn:
                    dx = Width - 1 - x;
                    dy = Height - 1 - y;
                    break;
                case EExportRotation::CounterClockwise90:
                    dx = y;
                    dy = Width - 1 - x;
                    break;
                default:
                    break;
                }

                const uint8_t* source = Rgb.data() + (static_cast<size_t>(y) * Width + x) * 3;
                uint8_t* destination = rotated.data() + (static_cast<size_t>(dy) * rotatedWidth + dx) * 3;
                std::copy_n(source, 3, destination);
            }
        }

        Rgb.swap(rotated);

        if (SwapsDimensions(Rotation))
        {
            std::swap(Width, Height);
        }
    }

    // 将源像素与目标像素投影到相同的整数坐标系，避免浮点边界遗漏或重复计算。
    // 一个源像素占 DstSize 个单位，一个目标像素占 SrcSize 个单位。
    struct FAreaSpan
    {
        FAreaSpan(int32_t Index, int32_t SrcSize, int32_t DstSize)
            : Start(static_cast<int64_t>(Index) * SrcSize)
            , Stop(Start + SrcSize)
            , Step(DstSize)
            , Begin(static_cast<int32_t>(Start / Step))
            , End(static_cast<int32_t>((Stop + Step - 1) / Step))
        {}

        uint64_t Overlap(int32_t SourceIndex) const
        {
            const int64_t left = static_cast<int64_t>(SourceIndex) * Step;
            return static_cast<uint64_t>(std::min(Stop, left + Step) - std::max(Start, left));
        }

        int64_t Start;
        int64_t Stop;
        int32_t Step;
        int32_t Begin;
        int32_t End;
    };

    // 面积平均：整数倍缩小时直接求和，其余比例按每个源像素的实际覆盖面积加权。
    void ResampleArea(
        const std::vector<uint8_t>& Src, int32_t SrcWidth, int32_t SrcHeight,
        std::vector<uint8_t>& Dst, int32_t DstWidth, int32_t DstHeight)
    {
        const bool bWholePixels = SrcWidth % DstWidth == 0 && SrcHeight % DstHeight == 0;
        const uint64_t area = bWholePixels
            ? static_cast<uint64_t>(SrcWidth / DstWidth) * (SrcHeight / DstHeight)
            : static_cast<uint64_t>(SrcWidth) * SrcHeight;

        for (int32_t dy = 0; dy < DstHeight; ++dy)
        {
            const FAreaSpan y(dy, SrcHeight, DstHeight);

            for (int32_t dx = 0; dx < DstWidth; ++dx)
            {
                const FAreaSpan x(dx, SrcWidth, DstWidth);
                // 最坏累加值为 255 * 源像素数，大图缩成 1x1 会超过 uint32_t。
                uint64_t sum[kRgbChannels] = {};

                for (int32_t sy = y.Begin; sy < y.End; ++sy)
                {
                    const uint8_t* row = Src.data() + (static_cast<size_t>(sy) * SrcWidth + x.Begin) * kRgbChannels;
                    const uint64_t rowWeight = bWholePixels ? 1 : y.Overlap(sy);

                    for (int32_t sx = x.Begin; sx < x.End; ++sx, row += kRgbChannels)
                    {
                        const uint64_t weight = bWholePixels ? 1 : rowWeight * x.Overlap(sx);
                        sum[0] += row[0] * weight;
                        sum[1] += row[1] * weight;
                        sum[2] += row[2] * weight;
                    }
                }

                uint8_t* out = Dst.data() + (static_cast<size_t>(dy) * DstWidth + dx) * kRgbChannels;
                for (int32_t c = 0; c < kRgbChannels; ++c)
                {
                    out[c] = static_cast<uint8_t>((sum[c] + area / 2) / area);
                }
            }
        }
    }

    /**
     * 放大：双线性。面积平均在放大时会退化成最近邻，出现明显块状
     */
    void ResampleBilinear(
        const std::vector<uint8_t>& Src, int32_t SrcWidth, int32_t SrcHeight,
        std::vector<uint8_t>& Dst, int32_t DstWidth, int32_t DstHeight)
    {
        const float scaleX = static_cast<float>(SrcWidth) / static_cast<float>(DstWidth);
        const float scaleY = static_cast<float>(SrcHeight) / static_cast<float>(DstHeight);

        for (int32_t dy = 0; dy < DstHeight; ++dy)
        {
            // 按像素中心对齐，否则整幅图会偏移半个像素
            const float sy = std::max(0.0f, (dy + 0.5f) * scaleY - 0.5f);
            const int32_t y0 = std::min(static_cast<int32_t>(sy), SrcHeight - 1);
            const int32_t y1 = std::min(y0 + 1, SrcHeight - 1);
            const float fy = sy - static_cast<float>(y0);

            for (int32_t dx = 0; dx < DstWidth; ++dx)
            {
                const float sx = std::max(0.0f, (dx + 0.5f) * scaleX - 0.5f);
                const int32_t x0 = std::min(static_cast<int32_t>(sx), SrcWidth - 1);
                const int32_t x1 = std::min(x0 + 1, SrcWidth - 1);
                const float fx = sx - static_cast<float>(x0);

                const uint8_t* p00 = Src.data() + (static_cast<size_t>(y0) * SrcWidth + x0) * 3;
                const uint8_t* p01 = Src.data() + (static_cast<size_t>(y0) * SrcWidth + x1) * 3;
                const uint8_t* p10 = Src.data() + (static_cast<size_t>(y1) * SrcWidth + x0) * 3;
                const uint8_t* p11 = Src.data() + (static_cast<size_t>(y1) * SrcWidth + x1) * 3;

                uint8_t* out = Dst.data() + (static_cast<size_t>(dy) * DstWidth + dx) * 3;

                for (int32_t c = 0; c < 3; ++c)
                {
                    const float top = p00[c] + (p01[c] - p00[c]) * fx;
                    const float bottom = p10[c] + (p11[c] - p10[c]) * fx;
                    const float value = top + (bottom - top) * fy;

                    out[c] = static_cast<uint8_t>(std::min(255.0f, std::max(0.0f, value + 0.5f)));
                }
            }
        }
    }

    const GUID& GetContainerFormat(EExportFormat Format)
    {
        switch (Format)
        {
        case EExportFormat::JPEG: return GUID_ContainerFormatJpeg;
        case EExportFormat::BMP:  return GUID_ContainerFormatBmp;
        case EExportFormat::PNG:
        default:                  return GUID_ContainerFormatPng;
        }
    }

    /**
     * 用 WIC 编码 PNG / JPEG / BMP
     *
     * @param Bgr 紧凑排列的 BGR8（WIC 的 24bpp 原生序）
     */
    bool EncodeWithWic(
        const std::vector<uint8_t>& Bgr,
        int32_t Width,
        int32_t Height,
        const FExportSettings& Settings,
        const std::string& OutputPath,
        std::string& OutError)
    {
        FScopedCoInitialize comInit;

        ComPtr<IWICImagingFactory> factory;
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));

        if (FAILED(hr))
        {
            OutError = u8"无法创建 WIC 工厂";

            return false;
        }

        ComPtr<IWICStream> stream;
        hr = factory->CreateStream(&stream);

        if (SUCCEEDED(hr))
        {
            hr = stream->InitializeFromFilename(ToWide(OutputPath).c_str(), GENERIC_WRITE);
        }

        if (FAILED(hr))
        {
            OutError = u8"无法创建输出文件（目录不存在或没有写权限）";

            return false;
        }

        ComPtr<IWICBitmapEncoder> encoder;
        hr = factory->CreateEncoder(GetContainerFormat(Settings.Format), nullptr, &encoder);

        if (SUCCEEDED(hr))
        {
            hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        }

        if (FAILED(hr))
        {
            OutError = u8"系统缺少该格式的编码器";

            return false;
        }

        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> frameProperties;
        hr = encoder->CreateNewFrame(&frame, &frameProperties);

        if (FAILED(hr))
        {
            OutError = u8"无法创建输出帧";

            return false;
        }

        if (Settings.Format == EExportFormat::JPEG && frameProperties)
        {
            PROPBAG2 option = {};
            option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");

            // VT_R4 不持有任何资源，直接构造即可，不必牵进 oleaut32 的 VariantInit/Clear
            VARIANT value = {};
            value.vt = VT_R4;
            value.fltVal = std::min(1.0f, std::max(0.01f, Settings.JpegQuality / 100.0f));

            frameProperties->Write(1, &option, &value);
        }

        hr = frame->Initialize(frameProperties.Get());

        if (SUCCEEDED(hr))
        {
            hr = frame->SetSize(static_cast<UINT>(Width), static_cast<UINT>(Height));
        }

        if (FAILED(hr))
        {
            OutError = u8"初始化输出帧失败";

            return false;
        }

        // 编码器不一定接受 24bppBGR（比如某些配置下会改成 32bpp），
        // 所以要看它回填成了什么，不一致就让 WIC 自己转换一次
        WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat24bppBGR;
        frame->SetPixelFormat(&pixelFormat);

        const UINT stride = static_cast<UINT>(Width) * 3;

        ComPtr<IWICBitmap> bitmap;
        hr = factory->CreateBitmapFromMemory(
            static_cast<UINT>(Width),
            static_cast<UINT>(Height),
            GUID_WICPixelFormat24bppBGR,
            stride,
            static_cast<UINT>(Bgr.size()),
            const_cast<BYTE*>(Bgr.data()),
            &bitmap);

        if (FAILED(hr))
        {
            OutError = u8"无法建立源位图";

            return false;
        }

        if (IsEqualGUID(pixelFormat, GUID_WICPixelFormat24bppBGR))
        {
            hr = frame->WriteSource(bitmap.Get(), nullptr);
        }
        else
        {
            ComPtr<IWICFormatConverter> converter;
            hr = factory->CreateFormatConverter(&converter);

            if (SUCCEEDED(hr))
            {
                hr = converter->Initialize(
                    bitmap.Get(), pixelFormat, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut);
            }

            if (SUCCEEDED(hr))
            {
                hr = frame->WriteSource(converter.Get(), nullptr);
            }
        }

        if (SUCCEEDED(hr))
        {
            hr = frame->Commit();
        }

        if (SUCCEEDED(hr))
        {
            hr = encoder->Commit();
        }

        if (FAILED(hr))
        {
            OutError = u8"写入文件失败";

            return false;
        }

        return true;
    }

    bool WriteFileBytes(const std::string& Path, const std::vector<uint8_t>& Bytes, std::string& OutError)
    {
        FILE* file = nullptr;
        const errno_t err = _wfopen_s(&file, ToWide(Path).c_str(), L"wb");

        if (err != 0 || !file)
        {
            OutError = u8"无法创建输出文件（目录不存在或没有写权限）";

            return false;
        }

        const size_t written = std::fwrite(Bytes.data(), 1, Bytes.size(), file);
        std::fclose(file);

        if (written != Bytes.size())
        {
            OutError = u8"写入文件失败（磁盘空间不足？）";

            return false;
        }

        return true;
    }
}

namespace FImageExporter
{
    const char* GetExtension(EExportFormat Format)
    {
        switch (Format)
        {
        case EExportFormat::JPEG: return ".jpg";
        case EExportFormat::BMP:  return ".bmp";
        case EExportFormat::WEBP: return ".webp";
        case EExportFormat::PNG:
        default:                  return ".png";
        }
    }

    const char* GetDisplayName(EExportFormat Format)
    {
        switch (Format)
        {
        case EExportFormat::JPEG: return "JPEG (.jpg)";
        case EExportFormat::BMP:  return "BMP (.bmp)";
        case EExportFormat::WEBP: return "WebP (.webp)";
        case EExportFormat::PNG:
        default:                  return "PNG (.png)";
        }
    }

    bool NeedsColorMatrix(EImageFormat SourceFormat, EExportFormat /*TargetFormat*/)
    {
        return FImageFormatDesc::Get(SourceFormat).ColorModel == EColorModel::YUV;
    }

    void GetTargetSize(
        const FExportSettings& Settings,
        int32_t SourceWidth,
        int32_t SourceHeight,
        int32_t& OutWidth,
        int32_t& OutHeight)
    {
        OutWidth = SourceWidth;
        OutHeight = SourceHeight;

        if (SourceWidth <= 0 || SourceHeight <= 0)
        {
            return;
        }

        if (SwapsDimensions(Settings.Rotation))
        {
            std::swap(SourceWidth, SourceHeight);
            OutWidth = SourceWidth;
            OutHeight = SourceHeight;
        }

        switch (Settings.ResizeMode)
        {
        case EExportResizeMode::Percent:
        {
            const float ratio = Settings.Percent / 100.0f;
            OutWidth = static_cast<int32_t>(std::lround(SourceWidth * ratio));
            OutHeight = static_cast<int32_t>(std::lround(SourceHeight * ratio));
            break;
        }

        case EExportResizeMode::Width:
        {
            if (Settings.TargetWidth > 0)
            {
                OutWidth = Settings.TargetWidth;
                // 高度由旋转后的宽高比推算，保证最终输出宽度符合设置
                OutHeight = static_cast<int32_t>(
                    std::lround(static_cast<double>(SourceHeight) * Settings.TargetWidth / SourceWidth));
            }
            break;
        }

        case EExportResizeMode::Original:
        default:
            break;
        }

        OutWidth = std::max(1, OutWidth);
        OutHeight = std::max(1, OutHeight);
    }

    std::string MakeOutputPath(const FExportSettings& Settings, const std::string& SourcePath)
    {
        std::vector<std::string> paths;
        std::string error;
        return PlanOutputPaths(Settings, { SourcePath }, paths, error) ? paths.front() : std::string();
    }

    bool PlanOutputPaths(
        const FExportSettings& Settings,
        const std::vector<std::string>& SourcePaths,
        std::vector<std::string>& OutPaths,
        std::string& OutError)
    {
        OutPaths.clear();
        OutError.clear();
        auto fail = [&OutError](const std::string& path) {
            OutError = FLocalization::Text(EUiText::ExportOutputPathUnavailable);
            OutError += "\n" + path;
            return false;
        };

        // 所有输入先占位，不能让前一个输出改写后面尚未读取的源文件。
        FExportReservations reservations;
        for (const auto& path : SourcePaths)
        {
            if (path.empty() ||
                reservations.Reserve(std::filesystem::u8path(path), EPathUse::Input) == EReservation::Error)
            {
                return fail(path);
            }
        }

        const std::string extension = GetExtension(Settings.Format);
        std::vector<std::string> paths;
        paths.reserve(SourcePaths.size());
        for (const auto& path : SourcePaths)
        {
            const auto source = std::filesystem::u8path(path);
            const auto directory = Settings.OutputDirectory.empty()
                ? source.parent_path()
                : std::filesystem::u8path(Settings.OutputDirectory);
            const std::string stem = source.stem().u8string();
            int32_t suffix = 0;
            for (; suffix < kMaxOutputPathCandidates; ++suffix)
            {
                const std::string name = suffix == 0 ? stem : stem + "_" + std::to_string(suffix);
                const auto candidate = directory / std::filesystem::u8path(name + extension);
                // 覆盖只适用于原始目标名，自动生成的后缀不能覆盖其他已有文件。
                const auto use = Settings.bOverwrite && suffix == 0 ? EPathUse::ReplaceOutput : EPathUse::NewOutput;
                const auto status = reservations.Reserve(candidate, use);
                if (status == EReservation::Error)
                {
                    return fail(candidate.u8string());
                }
                if (status == EReservation::Reserved)
                {
                    paths.push_back(candidate.u8string());
                    break;
                }
            }
            if (suffix == kMaxOutputPathCandidates)
            {
                LOGE("PlanOutputPaths", "No available output name after %d candidates", kMaxOutputPathCandidates);
                return fail((directory / std::filesystem::u8path(stem + extension)).u8string());
            }
        }

        OutPaths = std::move(paths);
        return true;
    }

    bool Export(
        const FImageData& Source,
        EBayerPattern BayerPattern,
        const FExportSettings& Settings,
        const std::string& OutputPath,
        std::string& OutError)
    {
        if (OutputPath.empty())
        {
            OutError = FLocalization::Text(EUiText::ExportOutputPathUnavailable);
            LOGE("Export", "No output path is available");
            return false;
        }

        if (!Source.IsValid())
        {
            OutError = u8"源图像无效";

            return false;
        }

        // 与直方图/差值同一套解读，导出的就是查看器里看到的那幅图
        std::vector<uint8_t> rgb;

        if (!FImageSampler::ConvertToRgb8(Source, Settings.Display, BayerPattern, rgb))
        {
            OutError = u8"该格式暂不支持转换为 RGB";

            return false;
        }

        int32_t sourceWidth = Source.GetWidth();
        int32_t sourceHeight = Source.GetHeight();

        int32_t targetWidth = sourceWidth;
        int32_t targetHeight = sourceHeight;
        GetTargetSize(Settings, sourceWidth, sourceHeight, targetWidth, targetHeight);

        RotateRgb8(rgb, sourceWidth, sourceHeight, Settings.Rotation);

        if (targetWidth != sourceWidth || targetHeight != sourceHeight)
        {
            std::vector<uint8_t> resized(static_cast<size_t>(targetWidth) * targetHeight * 3);

            if (targetWidth < sourceWidth || targetHeight < sourceHeight)
            {
                ResampleArea(rgb, sourceWidth, sourceHeight, resized, targetWidth, targetHeight);
            }
            else
            {
                ResampleBilinear(rgb, sourceWidth, sourceHeight, resized, targetWidth, targetHeight);
            }

            rgb.swap(resized);
        }

        if (Settings.Format == EExportFormat::WEBP)
        {
            // Windows 只带 WebP 解码器不带编码器，这条路径走项目自带的 VP8L 编码器
            std::vector<uint8_t> file;

            if (!FWebpEncoder::EncodeLosslessRgb8(rgb.data(), targetWidth, targetHeight, file, OutError))
            {
                return false;
            }

            return WriteFileBytes(OutputPath, file, OutError);
        }

        // WIC 的 24bpp 是 BGR 序
        std::vector<uint8_t> bgr(rgb.size());

        for (size_t i = 0; i + 2 < rgb.size(); i += 3)
        {
            bgr[i + 0] = rgb[i + 2];
            bgr[i + 1] = rgb[i + 1];
            bgr[i + 2] = rgb[i + 0];
        }

        return EncodeWithWic(bgr, targetWidth, targetHeight, Settings, OutputPath, OutError);
    }
}
