    static void RunViewerChecks(FMainDockSpace& app, const fs::path& root)
    {
        auto& viewer = *app.ImageViewer;
        auto& main = *app.Document;
        auto& compare = *app.CompareDocument;
        auto& io = ImGui::GetIO();
        auto& platform = ImGui::GetPlatformIO();
        const auto oldClipboard = platform.Platform_SetClipboardTextFn;
        void* oldData = platform.Platform_ClipboardUserData;
        std::string clipboard;
        // 接收真实右键回调的文本，但绝不覆盖用户的系统剪贴板。
        platform.Platform_ClipboardUserData = &clipboard;
        platform.Platform_SetClipboardTextFn = [](ImGuiContext* ctx, const char* value) {
            *static_cast<std::string*>(ctx->PlatformIO.Platform_ClipboardUserData) = value;
        };

        constexpr int kSmallWidth = 640, kSmallHeight = 480;
        constexpr int kLargeWidth = 1920, kLargeHeight = 1080;
        constexpr uint8_t kSmallGray = 0x22, kLargeGray = 0x55;
        const auto assign = [&](FImageDocument& doc, const char* name, int width, int height, uint8_t gray) {
            auto image = std::make_unique<FImageData>();
            image->SetSize(width, height);
            image->SetFormat(EImageFormat::Grayscale8);
            image->AllocatePixelData(static_cast<size_t>(width) * height);
            std::fill_n(image->GetPixelData(), image->GetPixelDataSize(), gray);
            doc.SetImageData(std::move(image), (root / name).u8string());
            Check(doc.IsValid(), "Viewer fixture has pixels and a texture");
        };

        constexpr float kDivider = 2.0f, kPaneWidth = 400.0f, kPaneHeight = 300.0f;
        ImVec2 canvas(kPaneWidth * 2 + kDivider, kPaneHeight * 2 + kDivider);
        // 仅画实际的 RenderImage，使用无边距窗口固定源点和屏幕点的对应关系。
        const auto render = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(canvas);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##ViewerWorkflow", nullptr, ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
            viewer.PendingPaneOverlayVisualCount = 0;
            viewer.RenderImage();
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::Render();
        };
        const auto hover = [&](ImVec2 mouse) {
            // AllowOverlap 要求上帧已命中，首帧创建窗口后也要让 ImGui 完成悬停判定。
            io.AddMousePosEvent(mouse.x, mouse.y);
            render();
            render();
            render();
        };
        const auto copy = [&](ImVec2 mouse) {
            clipboard.clear();
            hover(mouse);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            render();
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            render();
        };

        constexpr int kProbeX = 1000, kProbeY = 500;
        constexpr float kScale = 2.0f, kPixelCenter = 0.5f;
        for (bool largeOnLeft : {false, true})
        {
            auto& large = largeOnLeft ? main : compare;
            auto& small = largeOnLeft ? compare : main;
            assign(large, "large.gray", kLargeWidth, kLargeHeight, kLargeGray);
            assign(small, "small.gray", kSmallWidth, kSmallHeight, kSmallGray);
            app.ComparePanel->SetViewTarget(EViewTarget::SideBySide);
            app.UpdateViewTarget();
            viewer.SetTileLayout(ETileLayout::Horizontal);
            viewer.SetPanZoomSynchronized(false);
            FImageViewSettings view;
            view.DisplayMode = EDisplayMode::Manual;
            view.ManualScale = kScale;
            viewer.SetViewSettings(&small, view);
            view.bFlipH = true;
            view.RotationQuarters = largeOnLeft ? 2 : 1;
            viewer.SetViewSettings(&large, view);
            const float dx = (kProbeX + kPixelCenter - kLargeWidth / 2) * kScale;
            const float dy = (kProbeY + kPixelCenter - kLargeHeight / 2) * kScale;
            const ImVec2 center(largeOnLeft ? kPaneWidth / 2 : canvas.x - kPaneWidth / 2, canvas.y / 2);
            copy(ImVec2(center.x + (largeOnLeft ? dx : -dy), center.y + (largeOnLeft ? -dy : -dx)));
            Check(viewer.ProbeX == kProbeX && viewer.ProbeY == kProbeY &&
                  clipboard.find(largeOnLeft ? "large.gray\tsmall.gray" : "small.gray\tlarge.gray") != std::string::npos &&
                  clipboard.find(FLocalization::Text(EUiText::ProbeOutOfBounds)) != std::string::npos &&
                  clipboard.find(largeOnLeft ? "\t85\t-\t-\r\n" : "\t-\t85\t-\r\n") != std::string::npos,
                  "Rotated mirrored non-overlap keeps the valid file, source coordinate and value");
            copy(ImVec2(largeOnLeft ? canvas.x - kPaneWidth / 2 : kPaneWidth / 2, canvas.y / 2));
            Check(clipboard.find(largeOnLeft ? "\t85\t34\t+51\r\n" : "\t34\t85\t-51\r\n") != std::string::npos,
                  "Overlapping source coordinate still reports both values and signed difference");
        }
        // 两个目录的同名文件由槽位列区分，浮窗省略显示不应截断或混入完整磁盘路径。
        constexpr size_t kLongStemLength = 180;
        const std::string sharedName = std::string(kLongStemLength, 'x') + ".gray";
        assign(main, ("left/" + sharedName).c_str(), kLargeWidth, kLargeHeight, kLargeGray);
        assign(compare, ("right/" + sharedName).c_str(), kSmallWidth, kSmallHeight, kSmallGray);
        copy(ImVec2(kPaneWidth / 2, canvas.y / 2));
        const std::string headings = std::string(FLocalization::Text(EUiText::MainImage)) +
            "\t" + FLocalization::Text(EUiText::CompareImage);
        Check(clipboard.find(headings) != std::string::npos &&
              clipboard.find("\t" + sharedName + "\t" + sharedName + "\t-\r\n") != std::string::npos &&
              clipboard.find("\t85\t-\t-\r\n") != std::string::npos,
              "Long identical file names remain separate under main and comparison headers");
        platform.Platform_SetClipboardTextFn = oldClipboard;
        platform.Platform_ClipboardUserData = oldData;

        for (bool horizontal : {true, false})
        {
            const ImVec2 start(horizontal ? canvas.x - kPaneWidth / 2 : canvas.x / 2,
                               horizontal ? canvas.y / 2 : canvas.y - kPaneHeight / 2);
            const ImVec2 end(canvas.x - start.x, canvas.y - start.y);
            viewer.SetTileLayout(horizontal ? ETileLayout::Horizontal : ETileLayout::Vertical);
            for (bool linked : {false, true})
            {
                viewer.SetViewSettings(&main, {});
                viewer.SetViewSettings(&compare, {});
                viewer.SetPanZoomSynchronized(linked);
                hover(start);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                render();
                io.AddMousePosEvent(end.x, end.y);
                render();
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                render();
                const auto a = viewer.GetViewSettings(&main);
                const auto b = viewer.GetViewSettings(&compare);
                Check(!viewer.PanningDocument && b.PanOffsetX == end.x - start.x && b.PanOffsetY == end.y - start.y &&
                      a.PanOffsetX == (linked ? b.PanOffsetX : 0) && a.PanOffsetY == (linked ? b.PanOffsetY : 0),
                      "Cross-divider drag keeps the pressed pane and respects linked pan");
            }
        }

        // 鼠标离开画布仍由按下侧接收位移，按 Escape 取消后保持按住也不能继续移动。
        viewer.SetPanZoomSynchronized(false);
        viewer.SetViewSettings(&main, {});
        viewer.SetViewSettings(&compare, {});
        const ImVec2 bottom(canvas.x / 2, canvas.y - kPaneHeight / 2);
        const float outside = canvas.x + 1;
        hover(bottom);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        render();
        io.AddMousePosEvent(outside, bottom.y);
        render();
        Check(viewer.PanningDocument == &compare && viewer.GetViewSettings(&main).PanOffsetX == 0 &&
              viewer.GetViewSettings(&compare).PanOffsetX == outside - bottom.x,
              "Dragging outside the canvas keeps the pressed document");
        io.AddKeyEvent(ImGuiKey_Escape, true);
        render();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        render();
        hover(bottom);
        Check(!viewer.PanningDocument && viewer.GetViewSettings(&compare).PanOffsetX == outside - bottom.x &&
              viewer.GetViewSettings(&main).PanOffsetX == 0, "Escape stops the current pan until the next press");
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        render();

        hover(bottom);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        render();
        Check(viewer.PanningDocument == &compare, "A new press starts a new pan after cancellation");
        app.ClearCompareDocument();
        app.UpdateViewTarget();
        io.AddMousePosEvent(bottom.x + 1, bottom.y);
        render();
        Check(!viewer.PanningDocument && viewer.GetViewSettings(&main).PanOffsetX == 0,
              "Closing the pressed document never transfers its drag to the remaining image");
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        render();

        // 用较小夹具形成同样的 1% / 2% 自适应几何，避免测试依赖 GPU 的最大纹理边长。
        constexpr int kWideWidth = 5000, kWideHeight = 2000;
        constexpr float kOnePercent = 0.01f, kTwoPercent = 0.02f;
        constexpr float kAnchorX = 7.0f, kAnchorY = 5.0f;
        assign(main, "wide.gray", kWideWidth, kWideHeight, kLargeGray);
        app.UpdateViewTarget();
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        for (float scale : {kOnePercent, kTwoPercent, 1.0f})
        {
            canvas = ImVec2(scale == 1.0f ? kPaneWidth : kWideWidth * scale, kPaneHeight);
            viewer.SetViewSettings(&main, {});
            if (scale == 1.0f) viewer.SetDisplayMode(EDisplayMode::OneToOne);
            hover(ImVec2(canvas.x / 2 + kAnchorX, canvas.y / 2 + kAnchorY));
            const int x = viewer.ProbeX, y = viewer.ProbeY;
            Check(x >= 0 && y >= 0 && viewer.GetZoom() == scale, "Viewer starts at expected scale");
            for (float wheel : {-1.0f, 1.0f})
            {
                const float old = viewer.GetZoom();
                io.AddMouseWheelEvent(0.0f, wheel);
                render();
                Check((wheel < 0 ? viewer.GetZoom() <= old : viewer.GetZoom() > old) &&
                      std::abs(viewer.ProbeX - x) <= 1 && std::abs(viewer.ProbeY - y) <= 1,
                      "Ctrl-wheel preserves the source pixel within one pixel");
            }
            const auto saved = viewer.GetViewSettings(&main);
            viewer.SetViewSettings(&main, saved);
            Check(viewer.GetViewSettings(&main).ManualScale == saved.ManualScale, "Restoring a small zoom keeps its exact scale");
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        render();
        hover(ImVec2(canvas.x / 2, canvas.y / 2));
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        render();
        Check(viewer.PanningDocument == &main, "The last visible image starts a pan");
        app.ClearMainDocument();
        app.UpdateViewTarget();
        render();
        Check(!viewer.PanningDocument && viewer.ProbeX < 0 && viewer.ProbeY < 0,
              "An empty canvas releases the drag and probe even when the document slot is unchanged");
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        render();
    }
