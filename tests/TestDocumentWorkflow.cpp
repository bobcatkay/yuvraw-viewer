// 用真实加载、纹理、面板回调和 PNG 读回验证跨模块流程。隐藏窗口，不操作用户桌面。
#include "Core/FMainDockSpace.h"
#include "Core/FLogger.h"
#include "Image/FImageLoader.h"
#include "gl/FTexture.h"
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <imgui.h>

#include <chrono>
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
    constexpr int kRgbaChannels = 4;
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

        // 模态窗口打开后切换文档，旧请求必须整体拒绝。
        app.RequestExportCurrentImage();
        app.OpenPath(original);
        Wait(app);
        const bool queued = panel.OnPreview(panel.Settings, panel.Request);
        Wait(app);
        Check(queued && !panel.PreviewTexture, "Stale export dialog cannot preview replacement pixels");
        panel.OnExport(panel.Settings, panel.Request);
        Check(!app.AsyncJob.IsRunning() && panel.Result.bHasError, "Stale export dialog is rejected");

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
        Check(compare.HasFailedLoad() && app.GetTargetDocument() == &compare &&
              compare.GetEditSource().FilePath == second && !app.ImageViewer->IsSideBySide(),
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

        app.OpenPath(broken.u8string());
        Wait(app);
        panel.bRequestOpen = false;
        app.RequestExportCurrentImage();
        app.ComputeDiff(1);
        Check(!panel.bRequestOpen && !app.AsyncJob.IsRunning() && main.GetFilePath() == original &&
              main.GetEditSource().FilePath == broken.u8string() && !main.IsValid() &&
              main.GetDisplaySettings().ExposureStops == 1, "Failed main retains only the prior preview");
        app.ClearMainDocument();
        Check(main.IsValid() && main.GetFilePath() == second && !compare.IsValid(),
              "Closing failed main promotes only the correct comparison");
        app.OpenComparePath(original);
        Wait(app);
        app.OpenComparePath(broken.u8string());
        Wait(app);
        app.ComputeDiff(1);
        Check(compare.HasFailedLoad() && compare.GetFilePath() == original && !app.AsyncJob.IsRunning() &&
              !app.ImageViewer->IsSideBySide(), "Failed replacement cannot compare stale pixels");
        app.ClearMainDocument();
        Check(!main.IsValid() && main.GetEditSource().FilePath == broken.u8string() &&
              main.GetFilePath() == original, "Closing main preserves the draft separately from preview");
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
