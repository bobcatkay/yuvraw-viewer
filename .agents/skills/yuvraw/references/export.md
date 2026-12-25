# 导出流程与 WebP 编码

在修改导出入口、批量参数、重采样、保存路径或 WebP 码流时读取。

本页内容：

- [导出](#导出)
- [WebP：为什么有一个自研编码器](#webp为什么有一个自研编码器)

## 导出

入口两个，都汇到 `FExportPanel` 这一个模态弹窗：

| 入口 | 源 | 说明 |
|---|---|---|
| 文件菜单"导出..."（Ctrl+E） | **已加载的那幅图** | `bUseLoadedImage = true`，不重新读盘 |
| 文件浏览器右键"导出..." | 选中的一个或多个文件 | 逐个读盘，支持批量 |

菜单导出绑定打开弹窗时的有效图像。平铺时取主图，差值图按主图目录和主名派生输出名。
`PerformExport()` 在确认时锁定弱引用并核对当前文档。图像已换代或加载失败导致源槽位清空时，拒绝本次导出。

文件列表右键导出单张和多张都重新读盘。主线程用 `BuildExportLoadPlan()` 为每项生成快照，
优先使用已打开的有效文档参数，其余与打开主图共用 `BuildFileLoadPlan()`。后台调用
`FAsyncImageLoader::DecodeOnCallingThread()`，自描述格式按文件头解码。
取实际成功候选的显示设置及解码结果的 CFA，保留有效位深、stride 和对齐。
`ResolveDisplay()` 优先保留本文件手动配置的 RAW 校正，其余使用当前帧 TXT 或默认值。

右键单张导出仅覆盖用户显式修改的 YUV 矩阵或范围。批量默认逐图解读，
仅在主图有效且勾选套用主图设置时统一使用主图加载参数和显示设置。
色彩矩阵仅对 YUV 生效，导出目标均为 SDR RGB8。

旋转支持不旋转、顺时针 90°、180°、逆时针 90°，由 `FExportSettings::Rotation` 控制。
先在 RGB8 上做整像素旋转，再等比例缩放，不改源图或查看器的朝向。
`Original` / `Percent` / `Width` 均保持旋转后的宽高比，`TargetWidth` 表示最终输出宽度。
输出尺寸预览与实际导出使用同一套计算。放大用双线性插值，缩小按覆盖面积加权，
整数倍缩小可直接累加完整像素。通道和与面积都用 64 位整数，最后统一舍入。

旋转下拉框右侧显示 80 个逻辑像素的正方形缩略图区域，窄窗口按可用宽度收缩。
缩略图保持源宽高比，旋转仅改变四角 UV，切换角度不重新解码或上传纹理。
`FMainDockSpace::PrepareExportPreview()` 复用 `FAsyncJob`。当前图从内存采样，文件导出在后台
加载首张图。预览与实际导出共用首张图的解码流程，以成功候选的显示配置和解码后的 CFA 排列采样，
并应用相同的 RAW 校正与用户显式选择的导出设置。缩略图最长边 160 像素，每点四个 SDR 样本，
无需分配整图 RGB 缓冲。色彩矩阵或范围改变时重新生成。
后台只生成 `FExportPreview`，主线程 `SetPreview()` 更新实际源尺寸并上传独立 RGB8 纹理。
文件列表导出时，首次解码完成前不使用文件名或旧缓存预填格式、尺寸和目标宽度。文件头或裸图实际解码结果决定
色彩矩阵是否可用及默认输出宽度，旋转 90° 时取源图高度。
面板持有纹理并在 GL Context 销毁前释放。加载失败显示占位与本地化提示，不阻止实际导出。

每次打开弹窗重置覆盖开关。`PlanOutputPaths()` 在写入前先登记所有输入，再按顺序分配所有输出。
路径按规范化名称忽略大小写比较，已有文件还核对卷与文件 ID，避免硬链接别名。
覆盖只允许替换批次外的原名目标。输入和已分配目标始终受保护，冲突时尝试 `_1` 至 `_9999`，
后缀名必须空闲。预检失败时报告路径并终止整批写入。单张 `MakeOutputPath()` 也复用这套规则。

导出成功的路径都收在 `FExportResult::OutputPaths` 里，面板用 `ImGui::TextLink`
列成可点的文件名，点击走 `FFileDialog::RevealInExplorer()`（`ILCreateFromPathW` +
`SHOpenFolderAndSelectItems`，不是 `explorer.exe /select,"..."` —— 后者要把路径
拼进命令行，逗号、空格、中文都得自己转义）。

### WebP：为什么有一个自研编码器

**Windows 只带 WebP 解码器，不带编码器。** 用
`IWICImagingFactory::CreateComponentEnumerator(WICEncoder, ...)` 枚举一遍就能看到：
编码器列表里有 BMP/GIF/JPEG/PNG/TIFF/WMPhoto/DDS/HEIF/JPEG-XL，**没有 WebP**；
解码器列表里才有 `Microsoft Webp Decoder`。项目又不引入第三方库，所以
`FWebpEncoder` 自己写了一个无损 VP8L 编码器。

范围刻意收窄：subtract-green + 预测器变换（全图固定 12 号，逐通道 `clamp(L+T-TL)`），
四个通道各做一次静态 Huffman，**不做 LZ77 回溯引用、不用色彩缓存、不用元 Huffman**。
所以压缩率不如 libwebp（连续色调约 4-12 bpp，纯噪声退化到 25 bpp），但输出完全合规。

写这类码流时最容易踩的三个坑，改动前先看清楚：

- **单符号前缀码在 VP8L 里是 0 位码**（解码器直接返回该符号，不消耗比特），
  与"写 1 位"的直觉冲突。`BuildPrefixCode()` 因此在只有一个符号时补一个永不使用的
  邻居符号，保证每个码至少两个符号 —— 代价是每像素多 1 位，换来不会静默错位。
- **元 Huffman 标志位只在最外层图像里存在**。变换携带的子图像（预测器图像）不读它，
  多写一位整条码流就错位。`WriteEntropyCodedImage()` 的 `bWriteMetaPrefixBit` 就管这个。
- **解码器按读到的相反顺序做逆变换**，所以书写顺序 = 编码时的施加顺序。
  现在是先 subtract-green 再预测。

验证手段是现成的：`tests/TestWebpEncoder.cpp` 编码后用**系统 WIC 解码器**读回来逐像素比对，
无损编码器错一位就会挂。改这个文件后一定要跑。

## 按需关联

- 涉及后台执行、文档像素生命周期或忙碌状态时，读 [异步任务与生命周期](async-lifecycle.md)。
- 调整源文件的格式识别或路径处理时，读 [文件加载与参数推断](loading.md)。
- 调整导出颜色时，读 [色彩管线与 HDR](color-and-hdr.md)；编码器与导出流程的必跑回归见 [构建与验证](build-and-test.md)。
