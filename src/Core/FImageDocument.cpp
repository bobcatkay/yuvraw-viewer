#include "FImageDocument.h"

#include "FAsyncImageLoader.h"
#include "FLocalization.h"
#include "Image/FImageFormatDesc.h"
#include "Image/FImageLoader.h"
#include "gl/FTexture.h"
#include "FUserSettings.h"
#include "Util.h"

#include <filesystem>
#include <exception>

namespace
{
    bool IsRegularFile(const std::string& FilePath)
    {
        std::error_code ec;
        return !FilePath.empty() &&
            std::filesystem::is_regular_file(std::filesystem::u8path(FilePath), ec);
    }

    FImageLoadAttempt MakeAutomaticAttempt(const char* Source)
    {
        FImageLoadAttempt attempt;
        attempt.Mode = EImageLoadMode::Automatic;
        attempt.DiagnosticSource = Source ? Source : "automatic";
        return attempt;
    }

    FImageLoadAttempt MakeExplicitAttempt(
        const FImageLoadParams& Params,
        const char* Source)
    {
        FImageLoadAttempt attempt;
        attempt.Mode = EImageLoadMode::Explicit;
        attempt.Params = Params;
        attempt.DiagnosticSource = Source ? Source : "explicit";
        return attempt;
    }
}

FImageDocument::FImageDocument() = default;

FImageDocument::~FImageDocument()
{
    Clear();
}

bool FImageDocument::Open(const std::string& InFilePath)
{
    if (!IsRegularFile(InFilePath))
    {
        LOGE("Open", "Not a regular file: %s", InFilePath.c_str());
        return false;
    }

    FImageLoadRequest request;
    request.Target = EImageLoadTarget::Main;
    request.FilePath = InFilePath;
    request.Attempts.push_back(MakeAutomaticAttempt("document automatic"));
    request.TextureLoadOptions = FUserSettings::GetTextureLoadOptions();

    FImageLoadResult result =
        FAsyncImageLoader::DecodeOnCallingThread(std::move(request));

    if (result.HasDecodedImage())
    {
        FAsyncImageLoader::UploadTextureOnCallingThread(result);
    }

    return CommitLoadResult(std::move(result));
}

bool FImageDocument::OpenWithParams(const std::string& InFilePath, const FImageLoadParams& InParams)
{
    if (!IsRegularFile(InFilePath))
    {
        LOGE("OpenWithParams", "Not a regular file: %s", InFilePath.c_str());
        return false;
    }

    FImageLoadRequest request;
    request.Target = EImageLoadTarget::Main;
    request.FilePath = InFilePath;
    request.Attempts.push_back(
        MakeExplicitAttempt(InParams, "document explicit"));
    request.TextureLoadOptions = FUserSettings::GetTextureLoadOptions();

    FImageLoadResult result =
        FAsyncImageLoader::DecodeOnCallingThread(std::move(request));

    if (result.HasDecodedImage())
    {
        FAsyncImageLoader::UploadTextureOnCallingThread(result);
    }

    return CommitLoadResult(std::move(result));
}

bool FImageDocument::Reload()
{
    const auto& source = GetEditSource();
    if (source.FilePath.empty())
    {
        return false;
    }

    return OpenWithParams(source.FilePath, source.Params);
}

bool FImageDocument::CommitLoadResult(FImageLoadResult&& Result, const FDisplaySettings* Settings)
{
    FImageSource next;
    next.FilePath = std::move(Result.FilePath);
    next.Params = Result.Params;
    next.FileSize = Result.FileSize;
    if (Settings)
    {
        next.Display = *Settings;
    }
    else if (GetEditSource().FilePath == next.FilePath)
    {
        next.Display = GetEditSource().Display;
    }

    const bool bPrepared =
        Result.HasDecodedImage() &&
        Result.TextureData &&
        Result.TextureData->IsValid();

    if (bPrepared)
    {
        next.Display = Result.ResolveDisplay(next.Display);
        // CPU 与 GPU 两份资源在主线程同一临界点替换；渲染回调在本帧稍后看到的
        // 要么全是旧资源，要么全是新资源，不会出现路径/像素/纹理跨代混搭。
        ImageData = std::move(Result.ImageData);
        TextureData = std::move(Result.TextureData);
        Source = std::move(next);
        FailedLoad.reset();
        LastError.clear();
    }
    else
    {
        FailedLoad = std::move(next);
        LastError = std::move(Result.LastError);
        if (LastError.empty())
        {
            LastError = FLocalization::Text(EUiText::TextureCreationFailed);
        }

        LOGE("CommitLoadResult", "Failed to prepare image (%s)", LastError.c_str());
    }

    // 成功与失败都只通知一次。失败仍需把实际采用的参数与可读错误回填到属性面板。
    if (OnChanged)
    {
        OnChanged();
    }

    return bPrepared;
}

void FImageDocument::SetImageData(std::unique_ptr<FImageData> InImageData, const std::string& InLabel)
{
    if (!InImageData || !InImageData->IsValid())
    {
        return;
    }

    // 计算产物没有源文件，用标签占位；Reload() 对它没有意义
    Source = {};
    Source.FilePath = InLabel;
    FailedLoad.reset();
    LastError.clear();

    Source.Params.SetDetectedFormat(InImageData->GetFormat());
    Source.Params.Width = InImageData->GetWidth();
    Source.Params.Height = InImageData->GetHeight();
    Source.Params.Stride = 0;

    ImageData = std::move(InImageData);

    if (!UpdateTexture() && LastError.empty())
    {
        LastError = FLocalization::Text(EUiText::TextureCreationFailed);
    }

    if (OnChanged)
    {
        OnChanged();
    }
}

void FImageDocument::Clear()
{
    ImageData.reset();

    if (TextureData)
    {
        TextureData->Destroy();
        TextureData.reset();
    }

    Source = {};
    FailedLoad.reset();
    LastError.clear();
}

void FImageDocument::TakeContentFrom(FImageDocument& Other)
{
    if (this == &Other)
    {
        return;
    }

    Clear();
    Source = std::move(Other.Source);
    FailedLoad = std::move(Other.FailedLoad);
    ImageData = std::move(Other.ImageData);
    TextureData = std::move(Other.TextureData);
    LastError = std::move(Other.LastError);
    Other.Clear();

    // 只转移内容，保留槽位对象及回调，避免面板借用指针与异步加载目标错位。
    LOGD("TakeDocumentContent", "%s", "Transferred image content between document slots");
}

bool FImageSource::IsSelfDescribing() const
{
    return !FilePath.empty() && FImageLoaderFactory::IsSelfDescribingFile(FilePath);
}

uint64_t FImageSource::GetImageSize() const
{
    if (IsSelfDescribing() || !Params.IsValid())
    {
        return 0;
    }

    return FImageFormatDesc::CalculateFrameSize(Params.Format, Params.Width, Params.Height, Params.Stride);
}

bool FImageDocument::SetParams(const FImageLoadParams& InParams)
{
    FImageLoadParams normalized = InParams;
    normalized.ConstrainStorageLayout();
    const FImageLoadParams& Params = GetEditSource().Params;

    const bool bChanged =
        normalized.Format != Params.Format ||
        normalized.Width != Params.Width ||
        normalized.Height != Params.Height ||
        normalized.Stride != Params.Stride ||
        normalized.BitsPerPixel != Params.BitsPerPixel ||
        normalized.BayerPattern != Params.BayerPattern ||
        normalized.ByteOrder != Params.ByteOrder ||
        normalized.SampleAlignment != Params.SampleAlignment;

    if (GetEditSource().FilePath.empty())
    {
        Source.Params = normalized;
        return false;
    }
    if (!bChanged)
    {
        return false;
    }

    return OpenWithParams(GetEditSource().FilePath, normalized);
}

bool FImageDocument::IsValid() const
{
    return !FailedLoad && ImageData && ImageData->IsValid() && TextureData && TextureData->IsValid();
}

bool FImageDocument::UpdateTexture()
{
    if (!ImageData || !ImageData->IsValid())
    {
        return false;
    }

    // 格式、尺寸与行跨距都没变时走 glTexSubImage2D，省一次纹理分配。
    // stride 必须一起比：它决定纹理上传时的 GL_UNPACK_ROW_LENGTH，而那是 Create() 时定死的
    const bool bCanReuse =
        TextureData &&
        TextureData->GetFormat() == ImageData->GetFormat() &&
        TextureData->GetWidth() == ImageData->GetWidth() &&
        TextureData->GetHeight() == ImageData->GetHeight() &&
        TextureData->GetStride() == ImageData->GetStride();

    if (bCanReuse && TextureData->UpdateFromImageData(ImageData.get()))
    {
        return true;
    }

    TextureData = std::make_unique<FTextureData>();

    FTextureCreateError textureError;
    if (!TextureData->CreateFromImageData(ImageData.get(), &textureError, FUserSettings::GetTextureLoadOptions()))
    {
        LastError = textureError.GetText();
        LOGE("UpdateTexture", "Failed to create texture, Format: %d, %dx%d",
             static_cast<int>(ImageData->GetFormat()), ImageData->GetWidth(), ImageData->GetHeight());

        TextureData.reset();
        return false;
    }

    return true;
}
