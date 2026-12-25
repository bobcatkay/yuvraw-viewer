// 由 FDocumentWorkflowTest 引入，复用已与真实用户目录隔离的设置和缓存路径。
static void RunSettingsChecks(FMainDockSpace& app, const fs::path& root)
{
    const auto previous = FUserSettings::GetDialogSettings();
    const auto settingsPath = root / "YUVRaw" / "settings.ini";
    const auto cachePath = FUserSettings::GetImageConfigCachePath();
    const auto backup = root / "before-settings.cache";
    auto& cache = app.ImageConfigCache;
    Check(cachePath.parent_path() == settingsPath.parent_path() && cache.SaveToFile(backup),
          "Settings workflow uses an isolated directory and preserves the previous cache");

    const auto applyWhileLocked = [&](const fs::path& file) {
        // 独占打开已有文件，模拟目标被占用而无法原子替换；离开本次调用即解除锁定。
        std::unique_ptr<std::FILE, decltype(&std::fclose)> lock(
            _wfsopen(file.c_str(), L"rb", _SH_DENYRW), &std::fclose);
        if (!lock) throw std::runtime_error("Settings workflow lock failed");
        return app.ApplySettingsDraft();
    };

    // 磁盘最初只有旧条目，内存多一条。缩容到一条后可用键名判断缓存是否实际替换成功。
    constexpr size_t kInitialCount = 2;
    constexpr int32_t kReducedCapacity = 1;
    constexpr const char* kOldKey = "settings-old.raw";
    constexpr const char* kNewKey = "settings-new.raw";
    FImageConfiguration entry;
    entry.LoadParams.SetDetectedFormat(EImageFormat::Bayer16);
    entry.LoadParams.Width = kSide;
    entry.LoadParams.Height = kSide;
    cache.Clear();
    cache.Put(kOldKey, entry);
    Check(cache.SaveToFile(cachePath), "Seed the previous image cache");
    cache.Put(kNewKey, entry);
    const auto diskContainsOnly = [&](const char* key) {
        FImageConfigCache loaded(kInitialCount);
        FImageConfiguration stored;
        return loaded.LoadFromFile(cachePath) && loaded.GetSize() == 1 && loaded.TryGet(key, stored);
    };

    app.SettingsLanguageDraft = previous.Language;
    app.SettingsTextureLoadOptionsDraft = previous.TextureLoadOptions;
    app.SettingsCacheCapacityDraft = static_cast<int32_t>(previous.ImageConfigCacheCapacity);
    auto palette = previous.ThemePalette;
    palette.Get(FUserSettings::EThemeColorRole::Accent).R ^= 1;
    app.SettingsThemePaletteDraft = palette;
    FUiTheme::SetPalette(palette);
    Check(applyWhileLocked(settingsPath) == EUiText::SettingsSaveFailed &&
          FUserSettings::GetDialogSettings() == previous && FUiTheme::GetPalette() == previous.ThemePalette &&
          app.SettingsThemePaletteDraft == palette && diskContainsOnly(kOldKey),
          "Theme-only save failure rolls back preview, keeps the draft and does not save the cache");

    app.SettingsThemePaletteDraft = previous.ThemePalette;
    app.SettingsCacheCapacityDraft = kReducedCapacity;
    Check(applyWhileLocked(settingsPath) == EUiText::SettingsSaveFailed &&
          FUserSettings::GetDialogSettings() == previous && cache.GetCapacity() == previous.ImageConfigCacheCapacity &&
          cache.GetSize() == kInitialCount && app.SettingsCacheCapacityDraft == kReducedCapacity,
          "Capacity-only save failure preserves the pending limit and all cached entries");

    app.SettingsThemePaletteDraft = palette;
    Check(applyWhileLocked(cachePath) == EUiText::SettingsCacheSaveFailed &&
          FUserSettings::GetThemePalette() == palette && FUiTheme::GetPalette() == palette &&
          FUserSettings::GetImageConfigCacheCapacity() == kReducedCapacity &&
          cache.GetCapacity() == kReducedCapacity && cache.GetSize() == 1 && diskContainsOnly(kOldKey),
          "Cache write failure is distinct from a settings failure and preserves the previous cache file");

    // 重试时反过来锁住 settings.ini，确保无须再次提交已成功保存的设置。
    Check(applyWhileLocked(settingsPath) == EUiText::SettingsSaved && diskContainsOnly(kNewKey),
          "Retrying the same settings writes the trimmed cache without rewriting settings.ini");
    app.SettingsThemePaletteDraft = previous.ThemePalette;
    app.SettingsCacheCapacityDraft = static_cast<int32_t>(previous.ImageConfigCacheCapacity);
    Check(app.ApplySettingsDraft() == EUiText::SettingsSaved && cache.LoadFromFile(backup) &&
          cache.SaveToFile(cachePath), "Restore the previous settings and image cache");
}
