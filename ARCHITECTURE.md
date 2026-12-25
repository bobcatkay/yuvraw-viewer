English | [简体中文](ARCHITECTURE.zh-CN.md)

# YUVRaw architecture

YUVRaw is a Windows desktop application built with C++17 / MSVC v145. GLFW manages windows, Dear ImGui docking supplies the interface, and rendering requests OpenGL 3.3 core at minimum. GLAD exposes additional APIs; this does not mean the application requires OpenGL 4.6. Build through `YUVRaw.sln`; the vcpkg manifest and source lock pin dependency versions and recipes.

## Module responsibilities

| Directory / module | Responsibility |
|---|---|
| `Application.cpp`, `Core/FApplication` | WinMain, lifetime, event loop, drag-and-drop entry, explicit shutdown |
| `Core/FWindow`, `FRenderer`, `FUiResources` | GLFW/GL contexts, ImGui, fonts/DPI, frame rendering; executable-relative assets and user-directory layout persistence |
| `Core/FLocalization`, `FUiText.inl` | Shared English/Chinese UI resources and stable translated window IDs; English is the default |
| `Core/FMainDockSpace` | Panel layout, coordination of main/comparison/difference images, shortcuts, and user-intent routing |
| `Core/FImageDocument` | One image's path, loading parameters, display settings, CPU pixels, and GPU texture |
| `Core/FAsyncImageLoader`, `FAsyncJob` | Bounded asynchronous loading, background difference/export, main-thread result commit |
| `Core/FUserSettings`, `FImageConfigCache` | Persistent settings and bounded image-property LRU; `FDirectoryImagePropertyHistory` stores session-only directory preferences |
| `Image/FImageFormatDesc` | Descriptors for formats, plane geometry, stride, bit depth, sampling layout, and editable properties |
| `Image/FRawImageLoader` | First-frame reads of headerless RGB/grayscale/YUV/Bayer, packed RAW unpacking, and endian conversion |
| `Image/FWicImageLoader`, `FDngImageLoader` | First-frame standard-image decoding and LibRaw DNG decoding |
| `Image/FImageLimits` | Dimensions, pixel counts, frame byte limits, and overflow-safe arithmetic |
| `Image/FColorTransform`, `FImageSampler` | CPU color reference, source RGB sampling, pixel probe, and SDR RGB8 conversion |
| `Image/FCodeHistogram.h` | Pure header-only logic for full bit-depth bins, out-of-range counts, and plot aggregation that preserves all counts |
| `Image/FImageCompare`, `FImageExporter`, `FWebpEncoder` | Differences/statistics, SDR RGB8 export, and in-project lossless VP8L encoding |
| `UI/` | File browser, viewer, properties, histogram, comparison, export, themes, icons, and tooltips |
| `gl/FTexture`, `FTextureData` | Single-texture resources and descriptor-driven multiplane texture creation/upload |
| `gl/FShader`, `FShaderManager`, `FShaders.h` | GLSL source and cached compilation on first format use |
| `Core/FHdrDisplay`, `FHdrPresenter` | Display HDR capabilities, GL/D3D11 interoperability, and scRGB presentation |
| `tests/`, `tools/` | Public regression, release validation, source and license delivery |

The directory on disk is `src/gl/`; existing project references to `src\GL\` resolve to the same location on Windows.

## From file opening to display

```mermaid
flowchart LR
    Input[Menu / drop / file list / CLI] --> Dock[FMainDockSpace]
    Dock --> Request[Path and parameter snapshot / request generation]
    Request --> Loader[FAsyncImageLoader]
    Loader --> Factory[FImageLoaderFactory]
    Factory --> RAW[FRawImageLoader]
    Factory --> WIC[FWicImageLoader]
    Factory --> DNG[FDngImageLoader / LibRaw]
    RAW --> Pixels[FImageData]
    WIC --> Pixels
    DNG --> Pixels
    Pixels --> Upload[Shared GL context upload / main-thread fallback]
    Upload --> Commit[Commit pixels and textures together on main thread]
    Commit --> Document[FImageDocument]
    Document --> Viewer[FImageViewer / GLSL]
    Document --> CPU[Probe / histogram / difference / export]
```

Self-describing images prioritize headers. Headerless inputs combine explicit parameters, image cache, directory preferences, and filename candidates; all entry points share resolution rules. The file list may replace the image in the current comparison slot; menus, recent files, and system drops always open the main image.

The loading mailbox keeps one running request and one latest pending request. Each new request increments the generation so stale decoding cannot replace a newer image. Background upload creates new textures, issues a fence and flush in the shared context, and hands them to the main thread for zero-wait polling. Mismatched function tables or unavailable shared contexts fall back to background decoding with main-thread upload. CPU pixels and textures change together; the previous image remains visible during loading.

If loading fails, the viewer clears the affected slot's canvas, resets its source, and releases its CPU pixels and GPU texture. The Properties panel keeps the file path and settings. Users can adjust the parameters and select **Retry** below the error message. If the comparison image fails to load, the main image remains visible. An empty workspace accepts the first comparison as its main image.

Background difference and export jobs defer new document commits. Workers never operate on ImGui or panel objects. Both inputs use the main image's RGB8 conversion settings for differences. Changing those settings clears the image and statistics. Gain affects only the visualization. The tiled probe and clipboard share a table that subtracts only compatible source channels.

## Formats and color

`FImageFormatDesc` drives frame sizes, plane geometry, texture formats, shader selection, and Properties. Append new enum values to preserve persisted numeric values; UI ordering is independent. Loading unpacks packed RAW into internal Bayer16 and handles endian conversion.

YCbCr matrix, primaries, and transfer function are independent and must not be inferred from bit depth. CPU `FColorTransform` and GLSL `FShaders.h` share decoding and color-stage mathematics; results are comparable at the same stage and output target. `FPixelSample::Rgb` provides SDR preview values for probe swatches, differences, and export. Its `SourceRgb` preserves source codes after YUV range/matrix conversion and before the transfer function, exposure, tone mapping, or clipping. Bayer uses bilinear interpolation in the sensor-code domain. LibRaw processes DNG metadata into sRGB RGBA8.

Histograms consistently use `SourceRgb`, retaining HLG/PQ encoding. `GetSourceBitDepth()` selects one bin per code over `0..2^depth-1`: P010 uses 10 bits despite its 16-bit container; configurable RAW uses its effective depth; RGB10_A2 uses 10-bit RGB independently of its 2-bit alpha; images already decoded to RGBA8 use 8 bits. Luma is an encoded-value brightness proxy, using the selected YUV matrix coefficients for YUV, rather than nit luminance.

`FSourceHistogramTask` reads an immutable image snapshot in the background. For images above 250,000 pixels, it first shows a reproducible stratified preview with the sampling percentage and then replaces it with exact counts. A change to the image or source interpretation cancels the previous calculation. Display-only changes such as exposure leave the calculation running.

`FCodeHistogram` uses 64-bit integer counts for every code and tracks underflow and overflow separately. The panel sums every bin into visible-width code intervals before applying the optional logarithmic count scale. Tooltips report each interval's actual code limits and untransformed sample count.

Current-image export verifies the pixel snapshot selected when the dialog opened. File exports share the viewer's decoding and RAW correction rules. Applying the main settings across a batch is optional. Before writing, the exporter reserves every input and output path and renames conflicts even when overwrite is enabled.

Export converts to SDR RGB8, applies the selected rotation, resamples with preserved aspect ratio, then encodes. Downscaling weights pixels by coverage using 64-bit sums. Upscaling uses bilinear interpolation. Output omits input alpha, sensor bit depth and HDR metadata.

## HDR and resource lifetime

The HDR main window composites an entire frame into an fp16 FBO, shares its texture with D3D11 through `WGL_NV_DX_interop2`, and presents through an scRGB swap chain. Presentation, display capabilities, and the user's HDR preference are managed separately. Failure falls back to SDR; detached ImGui viewports also use SDR. Actual HDR correctness requires compatible hardware; fp16 GPU numerical tests cannot substitute for display acceptance.

The application shuts down explicitly: stop background loading and wait for jobs → destroy documents/DockSpace → clear shaders → clear loaders → destroy Renderer/HDR/ImGui → destroy the main window/GLFW → close logging. Destroy GL resources while their contexts remain valid; do not depend on implicit static-object destruction order.

## Extension and validation

- New format: append its enum and descriptor, add CPU geometry/sampling and GPU format tests, and extend the factory only if a new file decoder is needed.
- New panel: define its document target and callback boundary; register both language resources and use the same stable window ID for its title and DockBuilder key.
- Color changes: update CPU and GLSL together; run color-reference and fp16 GPU comparisons.
- New source: explicitly update `.vcxproj`, `.filters`, and the source-distribution allowlist.

Full commands are in [building and testing](docs/BUILDING.md). Internal guidance lives in `.agents/skills/yuvraw/references/`; the public development workflow requires no AI tools.
