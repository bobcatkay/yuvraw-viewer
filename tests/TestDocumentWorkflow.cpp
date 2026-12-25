// 用真实加载、纹理、面板回调和 PNG 读回验证跨模块流程。隐藏窗口，不操作用户桌面。
#include "Core/FMainDockSpace.h"
#include "Core/FLocalization.h"
#include "Core/FLogger.h"
#include "Image/FImageLoader.h"
#include "UI/FUiTheme.h"
#include "gl/FShader.h"
#include "gl/FShaderManager.h"
#include "gl/FTexture.h"
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <share.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <crtdbg.h>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace
{
    namespace fs = std::filesystem;
    constexpr int kContextMajor = 3;
    constexpr int kContextMinor = 3;
    constexpr int kSide = 4;
    constexpr int kRgbChannels = 3;
    constexpr int kRgbaChannels = 4;
    constexpr float kPanelWidth = 960.0f;
    constexpr float kPanelHeight = 800.0f;
    constexpr int kStrideWords = kSide + 2;
    constexpr int kDepth = 12;
    constexpr uint16_t kSensorValue = 500;
    constexpr uint16_t kPadding = 4095;
    constexpr auto kTimeout = std::chrono::seconds(30);
    constexpr auto kPoll = std::chrono::milliseconds(1);

    void Check(bool Success, const char* Label)
    {
        if (!Success) throw std::runtime_error(Label);
        std::printf("[OK] %s\n", Label);
    }

    FImageLoadParams WriteFrames(const fs::path& Root)
    {
        std::ofstream txt(Root / "frame_4x4.txt");
        for (int frame = 0; frame < 2; ++frame)
        {
            std::ofstream raw(Root / ("frame_4x4_" + std::to_string(frame) + ".raw"), std::ios::binary);
            for (int y = 0; y < kSide; ++y)
            {
                for (int x = 0; x < kStrideWords; ++x)
                {
                    const uint16_t value = x < kSide ? kSensorValue + x + y : kPadding;
                    raw.write(reinterpret_cast<const char*>(&value), sizeof(value));
                }
            }
            txt << "[InputFrameIndex:" << frame << "]\nimageBitDepth:" << kDepth
                << "\nredGain:" << (frame + 1) << "\nblueGain:1\nCCM:1,0,0,0,1,0,0,0,1\n";
            for (int i = 0; i < FRawDisplaySettings::kCfaChannelCount; ++i)
            {
                txt << "blackLevel[" << i << "]:0\n";
            }
        }

        FImageLoadParams params;
        params.SetDetectedFormat(EImageFormat::Bayer16);
        params.Width = kSide;
        params.Height = kSide;
        params.Stride = sizeof(uint16_t) * kStrideWords;
        params.BitsPerPixel = kDepth;
        params.BayerPattern = EBayerPattern::RGGB;
        return params;
    }

    bool SamePixels(const std::string& Left, const std::string& Right)
    {
        const auto a = FImageLoaderFactory::LoadImage(Left);
        const auto b = FImageLoaderFactory::LoadImage(Right);
        if (!a || !b) throw std::runtime_error("PNG readback failed");
        return a->GetWidth() == b->GetWidth() && a->GetHeight() == b->GetHeight() &&
            a->GetPixelDataSize() == b->GetPixelDataSize() &&
            !std::memcmp(a->GetPixelData(), b->GetPixelData(), a->GetPixelDataSize());
    }

    bool HasEmptyImage(const FImageDocument& Document)
    {
        // 只判断 IsValid() 会漏掉被失败标志遮住的旧像素和纹理。
        const auto& params = Document.GetParams();
        return !Document.IsValid() && !Document.GetImageData() && !Document.GetTextureData() &&
            Document.GetFilePath().empty() && Document.GetFileSize() == 0 &&
            params.Format == EImageFormat::Unknown && params.Width == 0 && params.Height == 0 &&
            params.Stride == 0 && Document.GetDisplaySettings().ExposureStops == FDisplaySettings{}.ExposureStops;
    }

    bool HasOnlyFailedDraft(const FImageDocument& Document, const std::string& Path)
    {
        const auto& edit = Document.GetEditSource();
        const auto file = fs::u8path(Path);
        return HasEmptyImage(Document) && Document.HasFailedLoad() && !Document.GetLastError().empty() &&
            edit.FilePath == Path && edit.FileSize == (fs::exists(file) ? fs::file_size(file) : 0);
    }

    template<typename TPanel>
    ImGuiWindow* RenderPanel(TPanel& Panel, EUiText Title)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(kPanelWidth, kPanelHeight));
        Panel.Render();
        ImGui::Render();
        auto* window = ImGui::FindWindowByName(FLocalization::WindowTitle(Title));
        if (!window || !window->Active || window->Collapsed)
        {
            throw std::runtime_error("Expected an active panel");
        }
        return window;
    }

    bool DrawsImage(FImageViewer& Viewer)
    {
        // 查看器通过自定义绘制回调提交纹理；空画布仍有提示文字，不能只看顶点数。
        auto* window = RenderPanel(Viewer, EUiText::ImageViewer);
        for (const auto& command : window->DrawList->CmdBuffer)
        {
            if (command.UserCallback && command.UserCallback != ImDrawCallback_ResetRenderState) return true;
        }
        return false;
    }
}

struct FDocumentWorkflowTest
{
    static void Wait(FMainDockSpace& App)
    {
        const auto deadline = std::chrono::steady_clock::now() + kTimeout;
        while (App.PendingImageLoad || App.AsyncJob.IsRunning())
        {
            if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("Worker timeout");
            App.AsyncJob.Poll();
            if (!App.AsyncJob.IsRunning()) App.PollImageLoad();
            std::this_thread::sleep_for(kPoll);
        }
        App.UpdateViewTarget();
    }

    // 各组用例复用同一隐藏 GL 上下文与文档回调；按功能拆开，避免把测试接口暴露给应用。
#include "PropertyWorkflow.inl"
#include "ViewerWorkflow.inl"
#include "SettingsWorkflow.inl"

    static void RunFileChecks(FMainDockSpace& app, const fs::path& root)
    {
        constexpr int kWidth = 640;
        constexpr int kHeight = 480;
        constexpr int kStaleWidth = 1920;
        constexpr int kStaleHeight = 1080;
        const auto output = root / "output";
        fs::create_directories(output);
        FImageData rgb;
        rgb.SetFormat(EImageFormat::RGB8);
        rgb.SetSize(kWidth, kHeight);
        rgb.AllocatePixelData(kWidth * kHeight * kRgbChannels);
        std::fill_n(rgb.GetPixelData(), rgb.GetPixelDataSize(), 0);
        const auto photo = root / "photo_1920x1080_NV21.png";
        const auto renamed = root / "photo_800x600.png";
        std::string error;
        Check(FImageExporter::Export(rgb, kDefaultBayerPattern, {}, photo.u8string(), error),
              "Generated PNG with misleading size and format in filename");
        fs::copy_file(photo, renamed);

        // 缓存也可能来自已被替换的旧文件；宽度模式下不能把旧值当作手动指定的尺寸。
        FImageConfiguration stale;
        stale.LoadParams.SetDetectedFormat(EImageFormat::NV21);
        stale.LoadParams.Width = kStaleWidth;
        stale.LoadParams.Height = kStaleHeight;
        app.ImageConfigCache.Put(app.BuildImageConfigCacheKey(renamed.u8string()), stale);
        auto& panel = *app.ExportPanel;
        for (const auto& input : {photo, renamed})
        {
            panel.Settings.ResizeMode = EExportResizeMode::Width;
            panel.Settings.Rotation = EExportRotation::None;
            app.RequestExportFiles({input.u8string()});
            Check(panel.SourceFormat == EImageFormat::Unknown && !panel.SourceWidth && !panel.SourceHeight &&
                  !panel.Settings.TargetWidth && panel.bPreviewLoading, "File export waits for decoded dimensions");
            Check(panel.OnPreview(panel.Settings, panel.Request), "File preview queued");
            Wait(app);
            Check(panel.SourceWidth == kWidth && panel.SourceHeight == kHeight &&
                  panel.Settings.TargetWidth == kWidth && panel.SourceFormat == EImageFormat::RGBA8 &&
                  !FImageExporter::NeedsColorMatrix(panel.SourceFormat, panel.Settings.Format),
                  "PNG header determines original size, width and RGB controls");
            panel.Settings.OutputDirectory = output.u8string();
            panel.OnExport(panel.Settings, panel.Request);
            Wait(app);
            Check(!panel.Result.bHasError && panel.Result.OutputPaths.size() == 1 &&
                  SamePixels(input.u8string(), panel.Result.OutputPaths.front()),
                  "Width export preserves PNG dimensions and pixels across renames");
        }
        panel.bRequestOpen = false;
        panel.Settings.ResizeMode = EExportResizeMode::Original;

        const auto left = root / "A" / "shared" / "frame.png";
        const auto right = root / "B" / "shared" / "frame.png";
        for (const auto& path : {left, right})
        {
            fs::create_directories(path.parent_path());
            fs::copy_file(photo, path);
        }
        app.RecentFiles = {left.u8string(), right.u8string(), renamed.u8string()};
        auto labels = app.BuildRecentFileLabels(app.RecentFiles);
        Check(labels[0] == u8"frame.png  ·  A\\shared" && labels[1] == u8"frame.png  ·  B\\shared" &&
              labels.back() == renamed.filename().u8string(), "Recent menu uses only distinguishing directories");
        // 菜单激活后最近记录会重新排序。两次从首项向下移动并确认，应分别打开不同的同名项。
        auto& io = ImGui::GetIO();
        const auto flags = io.ConfigFlags;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        auto renderMenu = [&](bool open, std::string* menuText = nullptr) {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize(ImVec2(kPanelWidth, kPanelHeight));
            ImGui::Begin("##RecentFileTest");
            if (open) ImGui::OpenPopup(FLocalization::Text(EUiText::RecentFiles));
            if (menuText) ImGui::LogToBuffer();
            app.RenderRecentFilesMenu();
            if (menuText)
            {
                *menuText = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
            }
            ImGui::End();
            ImGui::Render();
        };
        auto pressKey = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true);
            renderMenu(false);
            io.AddKeyEvent(key, false);
            renderMenu(false);
        };
        for (const auto& path : {right, left})
        {
            renderMenu(true);
            renderMenu(false);
            renderMenu(false);
            const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
            if (stack.empty() || !stack.back().Window) throw std::runtime_error("Recent menu did not open");
            // 从当前焦点读取首行位置，避免测试依赖特定字体、缩放比例或菜单 ID 算法。
            auto* popup = stack.back().Window;
            const auto mouse = ImGui::WindowRectRelToAbs(popup, popup->NavRectRel[ImGuiNavLayer_Main]).GetCenter();
            io.AddMousePosEvent(mouse.x, mouse.y);
            std::string menuText;
            renderMenu(false, &menuText);
            Check(ImGui::GetHoveredID() != 0 && menuText.find(app.RecentFiles.front()) != std::string::npos &&
                  menuText.find(path.u8string()) == std::string::npos, "Recent menu hover shows only the matching full path");
            pressKey(ImGuiKey_DownArrow);
            pressKey(ImGuiKey_Enter);
            Wait(app);
            Check(app.Document->IsValid() && app.Document->GetFilePath() == path.u8string() &&
                  app.RecentFiles.front() == path.u8string(), "Recent menu keyboard navigation activates the correct same-name file");
        }
        io.ConfigFlags = flags;
    }

    static void Run(GLFWwindow* Window, const fs::path& Root)
    {
        const auto params = WriteFrames(Root);
        const auto first = (Root / "frame_4x4_0.raw").u8string();
        const auto second = (Root / "frame_4x4_1.raw").u8string();
        const auto broken = Root / "broken.png";
        std::ofstream(broken) << "invalid PNG";
        FUserSettings::SetCompareMode(FUserSettings::ECompareMode::SideBySide);
        FMainDockSpace app;
        app.Initialize(Window);
        auto& main = *app.Document;
        auto& compare = *app.CompareDocument;
        auto& panel = *app.ExportPanel;
        auto checkPreview = [&]() {
            // 夹具小于缩略图上限，四个子采样均命中同一源像素，可以与 WIC 的 PNG 解码逐字节比较。
            const auto png = FImageLoaderFactory::LoadImage(panel.Result.OutputPaths.front());
            const auto& texture = panel.PreviewTexture;
            if (!texture || !png || texture->GetWidth() != kSide || texture->GetHeight() != kSide ||
                panel.SourceWidth != kSide || panel.SourceHeight != kSide)
            {
                throw std::runtime_error("Missing or incorrectly sized export preview");
            }
            uint8_t rgba[kSide * kSide * kRgbaChannels] = {};
            glBindTexture(GL_TEXTURE_2D, texture->GetID());
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            glBindTexture(GL_TEXTURE_2D, 0);
            Check(glGetError() == GL_NO_ERROR && png->GetPixelDataSize() == sizeof(rgba) &&
                  !std::memcmp(rgba, png->GetPixelData(), sizeof(rgba)), "Async preview matches first PNG");
        };
        auto previewAndExport = [&]() {
            if (!panel.OnPreview(panel.Settings, panel.Request)) throw std::runtime_error("Preview rejected");
            Wait(app);
            panel.OnExport(panel.Settings, panel.Request);
            Wait(app);
            Check(!panel.Result.bHasError && panel.Result.OutputPaths.size() == panel.Request.SourcePaths.size(),
                  "Export produced one output per input");
            checkPreview();
        };
        auto exportFiles = [&](std::vector<std::string> paths) {
            if (paths.empty()) app.RequestExportCurrentImage();
            else app.RequestExportFiles(paths);
            previewAndExport();
            return panel.Result.OutputPaths;
        };

        app.OpenPathWithParams(second, params);
        Wait(app);
        Check(main.IsValid() && main.GetDisplaySettings().Raw.WhiteBalance[0] == 2 &&
              main.GetImageData()->GetSourceBitDepth() == kDepth, "Per-frame TXT and effective bit depth");
        const auto original = exportFiles({}).front();
        Check(SamePixels(original, exportFiles({second}).front()), "Current RAW and context export match");
        app.OpenPathWithParams(first, params);
        Wait(app);
        const auto batch = exportFiles({first, second});
        Check(!SamePixels(batch.front(), batch.back()), "Different frame settings produce different pixels");
        Check(SamePixels(original, batch.back()) && SamePixels(original, exportFiles({second}).front()),
              "Cached padded RAW matches across all three export paths");

        // 主图仍在编辑时，未缓存帧应复用兼容布局，但必须读取自己的校正。
        app.ImageConfigCache.Clear();
        app.DirectoryImagePropertyHistory.Clear();
        auto manual = main.GetDisplaySettings();
        manual.Raw.bConfigured = true;
        manual.Raw.WhiteBalance[2] = 2;
        app.ApplyDisplaySettings(manual);
        const auto manualExport = exportFiles({}).front();
        const auto mixed = exportFiles({first, second});
        Check(SamePixels(manualExport, mixed.front()) && SamePixels(original, mixed.back()),
              "Manual correction stays local while an uncached file inherits compatible padding");
        app.RequestExportFiles({second, first});
        panel.Request.bUseMainSettings = true;
        panel.Settings.Display = panel.Request.MainDisplay;
        previewAndExport();
        Check(!panel.Result.bHasError && panel.Result.OutputPaths.size() == mixed.size() &&
              SamePixels(manualExport, panel.Result.OutputPaths.front()),
              "Explicit main settings override per-frame correction");

        // 一个输出主名与另一个输入完全相同。使用非原始测试副本，读回核对两个不同目标。
        const auto input = (Root / "FRAME_4x4_0.png").u8string();
        fs::copy_file(fs::u8path(original), fs::u8path(input), fs::copy_options::overwrite_existing);
        for (bool reversed : {false, true})
        {
            std::vector<std::string> paths = { first, input };
            if (reversed) std::swap(paths.front(), paths.back());
            app.RequestExportFiles(paths);
            Check(!panel.Settings.bOverwrite, "New export resets overwrite");
            panel.Settings.bOverwrite = true;
            panel.OnExport(panel.Settings, panel.Request);
            Wait(app);
            const auto& outputs = panel.Result.OutputPaths;
            Check(!panel.Result.bHasError && outputs.size() == paths.size() &&
                  !fs::equivalent(fs::u8path(outputs.front()), fs::u8path(outputs.back())) &&
                  SamePixels(input, original) && SamePixels(outputs[reversed ? 1 : 0], manualExport) &&
                  SamePixels(outputs[reversed ? 0 : 1], original), "Batch collision preserves input in both orders");
        }

        // 换图成功或失败都必须拒绝先前弹窗中的预览与导出请求。
        auto checkStaleDialog = [&]() {
            const bool queued = panel.OnPreview(panel.Settings, panel.Request);
            Wait(app);
            Check(queued && !panel.PreviewTexture, "Stale export dialog cannot preview pixels");
            panel.OnExport(panel.Settings, panel.Request);
            Check(!app.AsyncJob.IsRunning() && panel.Result.bHasError && panel.Result.OutputPaths.empty(),
                  "Stale export dialog is rejected");
        };
        app.RequestExportCurrentImage();
        app.OpenPath(original);
        Wait(app);
        checkStaleDialog();

        for (bool picker : {false, true})
        {
            app.ClearMainDocument();
            if (picker) app.OpenPickedComparePath(original);
            else app.OpenComparePath(original);
            Wait(app);
            Check(main.IsValid() && main.GetFilePath() == original && !compare.IsValid() &&
                  app.GetDisplayedDocument() == &main, "First comparison becomes visible main image");
        }

        // 没有文件缓存时，对比图先沿用主图 RGBA8，所需字节超过这张 RAW。
        app.ImageConfigCache.Clear();
        app.OpenComparePath(second);
        Wait(app);
        Check(HasOnlyFailedDraft(compare, second) && app.GetTargetDocument() == &compare &&
              main.IsValid() && app.GetDisplayedDocument() == &main && !app.ImageViewer->IsSideBySide(),
              "Failed comparison is editable before tiling");
        app.PropertyPanel->SetLoadParams(params);
        app.SubmitPanelToDocument();
        Wait(app);
        Check(main.GetFilePath() == original && compare.IsValid() && app.ImageViewer->IsSideBySide(),
              "Retry fixes comparison without changing main image");

        app.ComputeDiff(1);
        Wait(app);
        Check(app.DiffDocument->IsValid() && app.ComparePanel->GetStats().bValid, "Difference ready");
        const double psnr = app.ComparePanel->GetStats().PSNR;
        app.InvalidateDifference(true);
        Check(!app.DiffDocument->IsValid() && app.ComparePanel->GetStats().PSNR == psnr &&
              app.ComparePanel->GetStats().bValid, "Changing gain drops only the visualization");
        app.ComputeDiff(2);
        Wait(app);
        auto display = main.GetDisplaySettings();
        display.ExposureStops = 1;
        app.ApplyDisplaySettings(display);
        Check(!app.ComparePanel->GetStats().bValid && !app.DiffDocument->IsValid() &&
              app.GetDisplayedDocument() == &main, "Display changes invalidate stats, image and export target");

        const auto* remainingPixels = compare.GetImageData();
        const auto* remainingTexture = compare.GetTextureData();
        app.OpenPath(broken.u8string());
        Wait(app);
        panel.bRequestOpen = false;
        app.RequestExportCurrentImage();
        app.ComputeDiff(1);
        Check(!panel.bRequestOpen && !app.AsyncJob.IsRunning() && HasOnlyFailedDraft(main, broken.u8string()) &&
              app.GetDisplayedDocument() == &main && !app.ImageViewer->IsSideBySide() && compare.IsValid(),
              "Failed main clears the canvas and blocks export and comparison");
        app.ClearMainDocument();
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == second && main.GetImageData() == remainingPixels &&
              main.GetTextureData() == remainingTexture && HasEmptyImage(compare) && !compare.HasFailedLoad(),
              "Closing failed main promotes only the correct comparison");
        app.OpenComparePath(original);
        Wait(app);
        Check(compare.IsValid() && compare.GetFilePath() == original, "Comparison ready before replacement");
        app.OpenComparePath(broken.u8string());
        Wait(app);
        app.ComputeDiff(1);
        Check(HasOnlyFailedDraft(compare, broken.u8string()) && !app.AsyncJob.IsRunning() &&
              !app.ImageViewer->IsSideBySide() && app.GetTargetDocument() == &compare &&
              app.GetDisplayedDocument() == &main && main.IsValid() && main.GetFilePath() == second &&
              main.GetImageData() == remainingPixels && main.GetTextureData() == remainingTexture,
              "Failed comparison clears only its own image and keeps the main image visible");
        const auto compareError = compare.GetLastError();
        app.ClearMainDocument();
        Wait(app);
        Check(HasOnlyFailedDraft(main, broken.u8string()) && main.GetLastError() == compareError &&
              app.GetTargetDocument() == &main && HasEmptyImage(compare) && !compare.HasFailedLoad() &&
              compare.GetLastError().empty(), "Closing main promotes the failed draft without any pixels");

        // 仅在本次测试的临时目录构造文本，走文件浏览器真实的选中回调。
        const auto ini = Root / "desktop.ini";
        std::ofstream(ini, std::ios::binary) << "[test]\ncaption=fixture\n";
        app.OpenPath(original);
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == original && DrawsImage(*app.ImageViewer),
              "PNG drawn before selecting desktop.ini");
        const auto oldTexture = main.GetTextureData()->GetTexture(0)->GetID();
        app.RequestExportCurrentImage();
        Check(panel.Request.LoadedImage.lock().get() == main.GetImageData(), "Dialog bound to the visible PNG");
        Check(app.OpenFileExplorerSelection(ini.u8string()), "File selection targets the main document");
        Wait(app);
        Check(fs::file_size(ini) > 0 && HasOnlyFailedDraft(main, ini.u8string()) && app.GetDisplayedDocument() == &main &&
              app.GetTargetDocument() == &main && !main.GetEditSource().IsSelfDescribing() &&
              app.PropertyPanel->GetSelectedFormat() == main.GetEditSource().Params.Format,
              "Selecting desktop.ini clears the PNG and keeps its failed request editable");
        Check(!glIsTexture(oldTexture) && !DrawsImage(*app.ImageViewer),
              "Previous PNG texture released and no image draw submitted");
        checkStaleDialog();

        // 无尺寸文件名配合显式错误 stride，保证失败与自动猜测、目录历史无关。
        const auto retry = Root / "retry.raw";
        fs::copy_file(fs::u8path(first), retry);
        app.OpenPath(original);
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == original, "PNG ready before invalid RAW stride");
        auto incorrect = params;
        incorrect.Stride *= 2;
        app.OpenPathWithParams(retry.u8string(), incorrect);
        Wait(app);
        Check(HasOnlyFailedDraft(main, retry.u8string()) && app.GetTargetDocument() == &main &&
              main.GetEditSource().Params.Stride == incorrect.Stride &&
              app.PropertyPanel->GetSelectedStride() == incorrect.Stride,
              "Failed RAW keeps the attempted stride in the property panel");
        app.PropertyPanel->SetStride(params.Stride);
        app.SubmitPanelToDocument();
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == retry.u8string() && !main.HasFailedLoad() &&
              main.GetLastError().empty() && main.GetImageData()->GetStride() == params.Stride &&
              main.GetImageData()->GetSourceBitDepth() == kDepth && app.GetDisplayedDocument() == &main,
              "Correcting only the stride retries the failed RAW and restores the canvas");

        // 使用独立 ImGui 上下文触发真实的重试按钮，验证自描述文件的只读字段不会禁用重试。
        const auto restored = Root / "restored.png";
        app.OpenFileExplorerSelection(restored.u8string());
        Wait(app);
        Check(HasOnlyFailedDraft(main, restored.u8string()) && app.GetTargetDocument() == &main,
              "Selecting a missing file clears the previous RAW");
        fs::copy_file(fs::u8path(original), restored);
        auto* properties = RenderPanel(*app.PropertyPanel, EUiText::Properties);
        ImGui::ActivateItemByID(properties->GetID(FLocalization::Text(EUiText::RetryLoad)));
        RenderPanel(*app.PropertyPanel, EUiText::Properties);
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == restored.u8string() && main.GetLastError().empty() &&
              DrawsImage(*app.ImageViewer), "Retry button restores PNG rendering without changing parameters");

        // 显式参数在检查文件存在性之前就应纳入草稿，否则文件恢复后会丢失 padding 和有效位深。
        const auto missing = Root / "missing.raw";
        auto hasExplicitDraft = [&](const FImageDocument& document) {
            const auto& draft = document.GetEditSource().Params;
            return HasOnlyFailedDraft(document, missing.u8string()) && draft.Format == params.Format &&
                draft.Width == params.Width && draft.Height == params.Height && draft.Stride == params.Stride &&
                draft.BitsPerPixel == params.BitsPerPixel && draft.BayerPattern == params.BayerPattern;
        };
        app.OpenPathWithParams(missing.u8string(), params);
        Wait(app);
        Check(hasExplicitDraft(main) && app.PropertyPanel->GetSelectedStride() == params.Stride,
              "Missing RAW keeps explicit parameters in the asynchronous workflow");
        FImageDocument sync;
        Check(sync.Open(original) && !sync.OpenWithParams(missing.u8string(), params) && hasExplicitDraft(sync),
              "Missing RAW clears the synchronous document and keeps explicit parameters");
        fs::copy_file(fs::u8path(first), missing);
        app.SubmitPanelToDocument();
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == missing.u8string() && main.GetLastError().empty() &&
              main.GetImageData()->GetStride() == params.Stride && main.GetImageData()->GetSourceBitDepth() == kDepth,
              "Retry restores the missing RAW with the original explicit parameters");
        Check(sync.Reload() && sync.IsValid() && sync.GetFilePath() == missing.u8string() &&
              sync.GetLastError().empty() && sync.GetImageData()->GetStride() == params.Stride &&
              sync.GetImageData()->GetSourceBitDepth() == kDepth, "Synchronous retry restores the missing RAW");

        // 文件不可读时也能从文件名回填自动识别的布局，无需先手工修改属性。
        const auto named = Root / "missing_4x4_RGB24.bin";
        app.OpenFileExplorerSelection(named.u8string());
        Wait(app);
        const auto detected = app.PropertyPanel->GetLoadParams();
        Check(HasOnlyFailedDraft(main, named.u8string()) && detected.Format == EImageFormat::RGB8 &&
              detected.Width == kSide && detected.Height == kSide, "Missing file keeps filename hints for retry");
        std::ofstream(named, std::ios::binary) << std::string(kSide * kSide * kRgbChannels, '\0');
        app.SubmitPanelToDocument();
        Wait(app);
        Check(main.IsValid() && main.GetFilePath() == named.u8string() &&
              main.GetImageData()->GetFormat() == EImageFormat::RGB8, "Retry uses the detected layout");

        auto clearImages = [&]() {
            app.ClearCompareDocument();
            app.ClearMainDocument();
            app.SyncPanelFromDocument();
            Wait(app);
        };
        clearImages();
        RunFileChecks(app, Root / "files");
        clearImages();
        fs::create_directory(Root / "property");
        RunPropertyChecks(app, Root / "property");
        clearImages();
        fs::create_directory(Root / "viewer");
        RunViewerChecks(app, Root / "viewer");
        clearImages();
        RunSettingsChecks(app, Root);
    }
};

int main()
{
    // 无人值守验收时把运行库断言交给测试日志，不能停在交互式对话框。
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_error_mode(_OUT_TO_STDERR);
    const auto root = fs::temp_directory_path() /
        ("YUVRawWorkflow-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    // 运行时会保存最近文件、对比模式和图片配置，测试不得触碰真实用户设置。
    if (!fs::create_directory(root) || _wputenv_s(L"APPDATA", root.c_str()) ||
        _wputenv_s(L"LOCALAPPDATA", root.c_str()) || !glfwInit()) return 1;
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, kContextMajor);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, kContextMinor);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    auto* window = glfwCreateWindow(kSide, kSide, "Workflow", nullptr, nullptr);
    if (!window) return 1;
    glfwMakeContextCurrent(window);
    if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress))) return 1;
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(kPanelWidth, kPanelHeight);
    // 无窗口后端时显式创建字体图集，让面板可以正常排版和接收激活事件。
    unsigned char* pixels = nullptr;
    int atlasWidth = 0, atlasHeight = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &atlasWidth, &atlasHeight);
    FImageLoaderFactory::InitializeDefaultLoaders();
    int code = 0;
    try
    {
        FDocumentWorkflowTest::Run(window, root);
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        code = 1;
    }
    FShaderManager::Get().Shutdown();
    FImageLoaderFactory::Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    // 日志与配置都在临时目录内，Windows 要求先关闭文件句柄。
    FLogger::Shutdown();
    std::error_code ec;
    fs::remove_all(root, ec);
    if (ec)
    {
        std::fprintf(stderr, "Cannot clean up workflow fixtures: %s\n", ec.message().c_str());
        return 1;
    }
    return code;
}
