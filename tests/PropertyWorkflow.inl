    // 从真实查看器回调读回着色器通道，防止面板单独修正了下拉框索引。
    static bool DrawsChannel(FImageViewer& viewer, EImageFormat format, EChannelView expected)
    {
        auto* shader = FShaderManager::Get().GetShaderForFormat(format);
        if (!shader || !shader->IsValid()) return false;
        const GLuint program = shader->GetProgramID();
        const GLint location = glGetUniformLocation(program, "uChannelMode");
        if (location < 0) return false;

        // 预置无效值，回调若提前返回，默认值 0 也不能让全彩断言误通过。
        GLint previous = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
        shader->Use();
        glUniform1i(location, -1);
        glUseProgram(previous);
        auto* drawList = RenderPanel(viewer, EUiText::ImageViewer)->DrawList;
        for (const auto& command : drawList->CmdBuffer)
        {
            if (command.UserCallback && command.UserCallback != ImDrawCallback_ResetRenderState)
            {
                command.UserCallback(drawList, &command);
            }
        }
        GLint actual = -1;
        glGetUniformiv(program, location, &actual);
        return glGetError() == GL_NO_ERROR && actual == static_cast<GLint>(expected);
    }

    static void RunPropertyChecks(FMainDockSpace& app, const fs::path& root)
    {
        // 同一份字节既可按 RGBA8 打开，又能按紧凑 NV12 重新解释。
        constexpr int kWidth = 96;
        constexpr int kHeight = 64;
        constexpr int kStride = kWidth * kRgbaChannels;
        const auto file = root / "channels_96x64.raw";
        const auto path = file.u8string();
        std::ofstream(file, std::ios::binary) << std::string(kStride * kHeight, 'x');
        auto& panel = *app.PropertyPanel;
        auto& document = *app.Document;
        FImageLoadParams wrong;
        wrong.SetDetectedFormat(EImageFormat::RGBA8);
        wrong.Width = kWidth;
        wrong.Height = kHeight;
        wrong.Stride = kStride * 2;
        app.OpenPathWithParams(path, wrong);
        Check(app.PendingImageLoad.has_value(), "Queued RGBA with invalid padding");
        const auto initialRequest = app.PendingImageLoad->RequestId;
        Wait(app);
        RenderPanel(panel, EUiText::Properties);
        Check(HasOnlyFailedDraft(document, path) && panel.GetSelectedStride() == wrong.Stride &&
              !panel.Candidates.empty() && panel.Candidates.front().bExact &&
              panel.Candidates.front().Width == kWidth && panel.Candidates.front().Height == kHeight,
              "Failed padded RGBA offers a tight candidate with identical dimensions");

        // 每次 Submit 都分配递增 ID，即使后台合并重复任务也能检出重复提交。
        panel.ApplyCandidate(kWidth, kHeight);
        Check(app.PendingImageLoad && app.PendingImageLoad->RequestId == initialRequest + 1,
              "Correcting only the stride submits once");
        Wait(app);
        Check(document.IsValid() && document.GetImageData()->GetStride() == kStride &&
              panel.GetSelectedStride() == kStride, "Same-size candidate repairs padding");
        panel.ApplyCandidate(kWidth, kHeight);
        Check(!app.PendingImageLoad, "Unchanged candidate submits nothing");
        panel.ApplyCandidate(kHeight, kWidth);
        Check(app.PendingImageLoad && app.PendingImageLoad->RequestId == initialRequest + 2,
              "Changing dimensions and stride submits once");
        Wait(app);
        Check(document.IsValid() && document.GetImageData()->GetWidth() == kHeight &&
              document.GetImageData()->GetHeight() == kWidth &&
              document.GetImageData()->GetStride() == kHeight * kRgbaChannels,
              "Candidate dimensions and stride committed together");

        const auto rgba = panel.GetLoadParams();
        auto alpha = document.GetDisplaySettings();
        alpha.ChannelView = EChannelView::Channel4;
        alpha.ExposureStops = 1.0f;
        auto checkChannel = [&](EImageFormat format, EChannelView channel, const char* label) {
            RenderPanel(panel, EUiText::Properties);
            Check(document.IsValid() && document.GetImageData()->GetFormat() == format &&
                  panel.GetSelectedFormat() == format && panel.GetDisplaySettings().ChannelView == channel &&
                  document.GetDisplaySettings().ChannelView == channel &&
                  document.GetDisplaySettings().ExposureStops == alpha.ExposureStops &&
                  DrawsChannel(*app.ImageViewer, format, channel), label);
        };
        app.ApplyDisplaySettings(alpha);
        checkChannel(EImageFormat::RGBA8, EChannelView::Channel4, "RGBA shows alpha in panel, document and shader");
        panel.ApplyFormatSelection(EImageFormat::NV12);
        Check(document.GetDisplaySettings().ChannelView == EChannelView::Channel4,
              "Pending format change keeps the previous RGBA channel");
        Wait(app);
        checkChannel(EImageFormat::NV12, EChannelView::Color, "RGBA alpha to NV12 resets all views to color");

        const auto nv12 = panel.GetLoadParams();
        panel.ApplyLoadParams(rgba, "RGBA preset");
        Wait(app);
        app.ApplyDisplaySettings(alpha);
        checkChannel(EImageFormat::RGBA8, EChannelView::Channel4, "RGBA preset supports alpha");
        panel.ApplyLoadParams(nv12, "YUV preset");
        Wait(app);
        checkChannel(EImageFormat::NV12, EChannelView::Color, "YUV preset clears alpha");

        // 经过实际关闭、配置文件写入与重新读取。额外模拟旧版写入的无效 YUV + A 组合。
        const auto cacheFile = root / "channels.cache";
        auto reopenCached = [&]() {
            Check(app.ImageConfigCache.SaveToFile(cacheFile), "Saved channel cache");
            app.ImageConfigCache.Clear();
            Check(app.ImageConfigCache.LoadFromFile(cacheFile), "Read channel cache");
            app.OpenPath(path);
            Check(app.PendingImageLoad && app.PendingImageLoad->bCacheHit, "Reopen uses the per-file configuration");
            Wait(app);
        };
        app.PendingDocumentClose = &document;
        app.ProcessPendingDocumentClose();
        FImageConfiguration saved;
        Check(app.TryGetCachedConfiguration(path, saved) && saved.LoadParams.Format == EImageFormat::NV12 &&
              saved.DisplaySettings.ChannelView == EChannelView::Color, "Cache records the normalized YUV channel");
        reopenCached();
        checkChannel(EImageFormat::NV12, EChannelView::Color, "Reopened YUV stays in color");
        app.PendingDocumentClose = &document;
        app.ProcessPendingDocumentClose();
        saved.DisplaySettings.ChannelView = EChannelView::Channel4;
        app.ImageConfigCache.Put(app.BuildImageConfigCacheKey(path), saved);
        reopenCached();
        checkChannel(EImageFormat::NV12, EChannelView::Color, "Obsolete YUV alpha in cache resets to color");
    }
