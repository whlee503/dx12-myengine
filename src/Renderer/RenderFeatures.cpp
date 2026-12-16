#include "Renderer/RenderFeatures.h"

#include <iterator>

namespace
{
    // 실행 인자 이름과 로그 이름은 같다.
    template <typename T>
    struct NamedValue
    {
        T value;
        const char* name;
    };

    constexpr NamedValue<RenderPath> kRenderPaths[] = {
        { RenderPath::Deferred, "deferred" },
        { RenderPath::Forward, "forward" },
    };
    constexpr NamedValue<GBufferLayout> kGBufferLayouts[] = {
        { GBufferLayout::OctRG16, "oct-rg16" },
        { GBufferLayout::XyzRGB10A2, "xyz-rgb10a2" },
        { GBufferLayout::XyzRGBA16F, "xyz-rgba16f" },
    };
    constexpr NamedValue<HdrFormat> kHdrFormats[] = {
        { HdrFormat::RGBA16F, "rgba16f" },
        { HdrFormat::R11G11B10F, "r11g11b10f" },
    };
    constexpr NamedValue<LightingPassType> kLightingPasses[] = {
        { LightingPassType::Pixel, "ps" },
        { LightingPassType::Compute, "cs" },
    };
    constexpr NamedValue<DebugView> kDebugViews[] = {
        { DebugView::None, "none" },
        { DebugView::BaseColor, "base-color" },
        { DebugView::Normal, "normal" },
        { DebugView::Metallic, "metallic" },
        { DebugView::Roughness, "roughness" },
        { DebugView::Occlusion, "occlusion" },
        { DebugView::Depth, "depth" },
        { DebugView::Cascade, "cascade" },
        { DebugView::Shadow, "shadow" },
        { DebugView::Diffuse, "diffuse" },
        { DebugView::Specular, "specular" },
        { DebugView::Motion, "motion" },
        { DebugView::RayTracingGeometry, "rt-geometry" },
        { DebugView::Reflection, "reflection" },
    };

    constexpr NamedValue<ShadowFilter> kShadowFilters[] = {
        { ShadowFilter::Hardware2x2, "1" },
        { ShadowFilter::Pcf3x3, "3x3" },
        { ShadowFilter::Pcf5x5, "5x5" },
    };
    constexpr NamedValue<DepthMode> kDepthModes[] = {
        { DepthMode::Standard, "standard" },
        { DepthMode::Reversed, "reversed" },
    };
    constexpr NamedValue<MotionVectorMode> kMotionVectorModes[] = {
        { MotionVectorMode::Off, "off" },
        { MotionVectorMode::Depth, "depth" },
        { MotionVectorMode::GBuffer, "gbuffer" },
    };
    constexpr NamedValue<TaaClamp> kTaaClamps[] = {
        { TaaClamp::None, "none" },
        { TaaClamp::Clamp, "clamp" },
        { TaaClamp::Clip, "clip" },
    };
    constexpr NamedValue<TaaHistoryFilter> kTaaHistoryFilters[] = {
        { TaaHistoryFilter::Bilinear, "bilinear" },
        { TaaHistoryFilter::CatmullRom, "catmull-rom" },
    };
    constexpr NamedValue<ShadowMethod> kShadowMethods[] = {
        { ShadowMethod::Cascaded, "csm" },
        { ShadowMethod::RayTraced, "rt" },
    };
    constexpr NamedValue<RtShadowPass> kRtShadowPasses[] = {
        { RtShadowPass::Mask, "mask" },
        { RtShadowPass::Inline, "inline" },
    };
    constexpr NamedValue<RtShadowCull> kRtShadowCulls[] = {
        { RtShadowCull::None, "none" },
        { RtShadowCull::Back, "back" },
        { RtShadowCull::Front, "front" },
    };
    constexpr NamedValue<ReflectionMethod> kReflectionMethods[] = {
        { ReflectionMethod::Off, "off" },
        { ReflectionMethod::RayTraced, "rt" },
    };
    constexpr NamedValue<RtReflectionResolution> kRtReflectionResolutions[] = {
        { RtReflectionResolution::Full, "full" },
        { RtReflectionResolution::Half, "half" },
    };
    constexpr NamedValue<RtReflectionSampling> kRtReflectionSamplings[] = {
        { RtReflectionSampling::Mirror, "mirror" },
        { RtReflectionSampling::Ggx, "ggx" },
    };
    constexpr NamedValue<RtReflectionMip> kRtReflectionMips[] = {
        { RtReflectionMip::Zero, "zero" },
        { RtReflectionMip::RayCone, "cone" },
    };
    constexpr NamedValue<RtReflectionComposite> kRtReflectionComposites[] = {
        { RtReflectionComposite::Pass, "pass" },
        { RtReflectionComposite::Lighting, "lighting" },
    };
    constexpr NamedValue<RtReflectionOverride> kRtReflectionOverrides[] = {
        { RtReflectionOverride::None, "none" },
        { RtReflectionOverride::Floor, "floor" },
        { RtReflectionOverride::All, "all" },
    };
    constexpr NamedValue<RtDenoiseMode> kRtDenoiseModes[] = {
        { RtDenoiseMode::Auto, "auto" },
        { RtDenoiseMode::Off, "off" },
        { RtDenoiseMode::Temporal, "temporal" },
        { RtDenoiseMode::Full, "full" },
    };
    constexpr NamedValue<RtDenoiseReprojection> kRtDenoiseReprojections[] = {
        { RtDenoiseReprojection::Surface, "surface" },
        { RtDenoiseReprojection::HitDistance, "hit" },
    };
    constexpr NamedValue<RtDenoiseHistory> kRtDenoiseHistories[] = {
        { RtDenoiseHistory::Pair, "pair" },
        { RtDenoiseHistory::Copy, "copy" },
    };

    template <typename T, size_t N>
    const char* NameOf(const NamedValue<T> (&table)[N], T value)
    {
        for (const NamedValue<T>& entry : table)
        {
            if (entry.value == value)
            {
                return entry.name;
            }
        }
        return "unknown";
    }

    bool Equals(std::wstring_view wide, const char* narrow)
    {
        size_t i = 0;
        for (; narrow[i] != '\0'; ++i)
        {
            if (i >= wide.size() || wide[i] != static_cast<wchar_t>(narrow[i]))
            {
                return false;
            }
        }
        return i == wide.size();
    }

    template <typename T, size_t N>
    bool Parse(const NamedValue<T> (&table)[N], std::wstring_view name, T& out)
    {
        for (const NamedValue<T>& entry : table)
        {
            if (Equals(name, entry.name))
            {
                out = entry.value;
                return true;
            }
        }
        return false;
    }
}

const char* RenderPathName(RenderPath value) { return NameOf(kRenderPaths, value); }
const char* GBufferLayoutName(GBufferLayout value) { return NameOf(kGBufferLayouts, value); }
const char* HdrFormatName(HdrFormat value) { return NameOf(kHdrFormats, value); }
const char* LightingPassTypeName(LightingPassType value) { return NameOf(kLightingPasses, value); }
const char* DebugViewName(DebugView value) { return NameOf(kDebugViews, value); }
const char* ShadowFilterName(ShadowFilter value) { return NameOf(kShadowFilters, value); }
const char* DepthModeName(DepthMode value) { return NameOf(kDepthModes, value); }
const char* MotionVectorModeName(MotionVectorMode value) { return NameOf(kMotionVectorModes, value); }
const char* TaaClampName(TaaClamp value) { return NameOf(kTaaClamps, value); }
const char* TaaHistoryFilterName(TaaHistoryFilter value) { return NameOf(kTaaHistoryFilters, value); }
const char* ShadowMethodName(ShadowMethod value) { return NameOf(kShadowMethods, value); }
const char* RtShadowPassName(RtShadowPass value) { return NameOf(kRtShadowPasses, value); }
const char* RtShadowCullName(RtShadowCull value) { return NameOf(kRtShadowCulls, value); }
const char* ReflectionMethodName(ReflectionMethod value) { return NameOf(kReflectionMethods, value); }
const char* RtReflectionResolutionName(RtReflectionResolution value) { return NameOf(kRtReflectionResolutions, value); }
const char* RtReflectionSamplingName(RtReflectionSampling value) { return NameOf(kRtReflectionSamplings, value); }
const char* RtReflectionMipName(RtReflectionMip value) { return NameOf(kRtReflectionMips, value); }
const char* RtReflectionCompositeName(RtReflectionComposite value) { return NameOf(kRtReflectionComposites, value); }
const char* RtReflectionOverrideName(RtReflectionOverride value) { return NameOf(kRtReflectionOverrides, value); }
const char* RtDenoiseModeName(RtDenoiseMode value) { return NameOf(kRtDenoiseModes, value); }
const char* RtDenoiseReprojectionName(RtDenoiseReprojection value) { return NameOf(kRtDenoiseReprojections, value); }
const char* RtDenoiseHistoryName(RtDenoiseHistory value) { return NameOf(kRtDenoiseHistories, value); }

bool ParseRenderPath(std::wstring_view name, RenderPath& out) { return Parse(kRenderPaths, name, out); }
bool ParseGBufferLayout(std::wstring_view name, GBufferLayout& out) { return Parse(kGBufferLayouts, name, out); }
bool ParseHdrFormat(std::wstring_view name, HdrFormat& out) { return Parse(kHdrFormats, name, out); }
bool ParseLightingPassType(std::wstring_view name, LightingPassType& out) { return Parse(kLightingPasses, name, out); }
bool ParseDebugView(std::wstring_view name, DebugView& out) { return Parse(kDebugViews, name, out); }
bool ParseShadowFilter(std::wstring_view name, ShadowFilter& out) { return Parse(kShadowFilters, name, out); }
bool ParseDepthMode(std::wstring_view name, DepthMode& out) { return Parse(kDepthModes, name, out); }
bool ParseMotionVectorMode(std::wstring_view name, MotionVectorMode& out) { return Parse(kMotionVectorModes, name, out); }
bool ParseTaaClamp(std::wstring_view name, TaaClamp& out) { return Parse(kTaaClamps, name, out); }
bool ParseTaaHistoryFilter(std::wstring_view name, TaaHistoryFilter& out) { return Parse(kTaaHistoryFilters, name, out); }
bool ParseShadowMethod(std::wstring_view name, ShadowMethod& out) { return Parse(kShadowMethods, name, out); }
bool ParseRtShadowPass(std::wstring_view name, RtShadowPass& out) { return Parse(kRtShadowPasses, name, out); }
bool ParseRtShadowCull(std::wstring_view name, RtShadowCull& out) { return Parse(kRtShadowCulls, name, out); }
bool ParseReflectionMethod(std::wstring_view name, ReflectionMethod& out) { return Parse(kReflectionMethods, name, out); }
bool ParseRtReflectionResolution(std::wstring_view name, RtReflectionResolution& out) { return Parse(kRtReflectionResolutions, name, out); }
bool ParseRtReflectionSampling(std::wstring_view name, RtReflectionSampling& out) { return Parse(kRtReflectionSamplings, name, out); }
bool ParseRtReflectionMip(std::wstring_view name, RtReflectionMip& out) { return Parse(kRtReflectionMips, name, out); }
bool ParseRtReflectionComposite(std::wstring_view name, RtReflectionComposite& out) { return Parse(kRtReflectionComposites, name, out); }
bool ParseRtReflectionOverride(std::wstring_view name, RtReflectionOverride& out) { return Parse(kRtReflectionOverrides, name, out); }
bool ParseRtDenoiseMode(std::wstring_view name, RtDenoiseMode& out) { return Parse(kRtDenoiseModes, name, out); }
bool ParseRtDenoiseReprojection(std::wstring_view name, RtDenoiseReprojection& out) { return Parse(kRtDenoiseReprojections, name, out); }
bool ParseRtDenoiseHistory(std::wstring_view name, RtDenoiseHistory& out) { return Parse(kRtDenoiseHistories, name, out); }

bool UsesRayTracedShadows(const RenderFeatures& features)
{
    return features.renderPath == RenderPath::Deferred && features.shadows.enabled
        && features.shadows.method == ShadowMethod::RayTraced;
}

bool UsesRayTracedReflections(const RenderFeatures& features)
{
    return features.renderPath == RenderPath::Deferred && features.reflections.method == ReflectionMethod::RayTraced;
}

bool UsesLightingReflectionComposite(const RenderFeatures& features)
{
    return UsesRayTracedReflections(features) && features.reflections.composite == RtReflectionComposite::Lighting;
}

RtDenoiseMode ResolveRtDenoiseMode(const ReflectionSettings& reflections)
{
    if (reflections.denoise.mode != RtDenoiseMode::Auto)
    {
        return reflections.denoise.mode;
    }
    return reflections.sampling == RtReflectionSampling::Ggx ? RtDenoiseMode::Full : RtDenoiseMode::Off;
}

bool UsesReflectionDenoise(const RenderFeatures& features)
{
    return UsesRayTracedReflections(features) && ResolveRtDenoiseMode(features.reflections) != RtDenoiseMode::Off;
}

bool NormalizeRenderFeatures(RenderFeatures& features)
{
    const RenderFeatures before = features;
    if (features.renderPath != RenderPath::Deferred)
    {
        features.debugView = DebugView::None;
        features.shadows.enabled = false;
        features.taa.enabled = false;
        features.motionVectors = MotionVectorMode::Off;
    }
    const bool shadowView = features.debugView == DebugView::Cascade || features.debugView == DebugView::Shadow;
    if (shadowView && !features.shadows.enabled)
    {
        features.debugView = DebugView::None;
    }
    if (features.depthMode == DepthMode::Reversed && !features.shadows.enabled)
    {
        features.depthMode = DepthMode::Standard;
    }
    if (features.taa.enabled && features.debugView != DebugView::None && features.debugView != DebugView::Motion)
    {
        features.taa.enabled = false;
    }
    if ((features.taa.enabled || features.debugView == DebugView::Motion) && features.motionVectors == MotionVectorMode::Off)
    {
        features.motionVectors = MotionVectorMode::Depth;
    }
    if (features.debugView == DebugView::RayTracingGeometry)
    {
        features.rayTracing.tlas = true;
    }
    if (UsesRayTracedShadows(features))
    {
        // RT 섀도우는 TLAS를 읽는다 (M6-3). 캐스케이드가 없으므로 캐스케이드 보기는 섀도우 항 보기로.
        features.rayTracing.tlas = true;
        if (features.debugView == DebugView::Cascade)
        {
            features.debugView = DebugView::Shadow;
        }
    }
    // RT 반사도 TLAS를 읽는다 (M6-4). 반사 보기는 RT 반사가 있을 때만.
    if (UsesRayTracedReflections(features))
    {
        features.rayTracing.tlas = true;
    }
    else if (features.debugView == DebugView::Reflection)
    {
        features.debugView = DebugView::None;
    }
    return !(before == features);
}

bool RenderFeaturesNeedPipelines(const RenderFeatures& from, const RenderFeatures& to)
{
    const auto gbufferMotion = [](const RenderFeatures& f) { return f.motionVectors == MotionVectorMode::GBuffer; };
    return from.gbufferLayout != to.gbufferLayout || from.hdrFormat != to.hdrFormat || from.lightingPass != to.lightingPass
        || from.shadows.enabled != to.shadows.enabled || from.shadows.filter != to.shadows.filter
        || from.shadows.slopeBias != to.shadows.slopeBias || from.depthMode != to.depthMode
        || gbufferMotion(from) != gbufferMotion(to) || UsesRayTracedShadows(from) != UsesRayTracedShadows(to)
        || (UsesRayTracedShadows(to) && from.shadows.rt.pass != to.shadows.rt.pass)
        || UsesLightingReflectionComposite(from) != UsesLightingReflectionComposite(to);
}

RenderFeatureChange ClassifyRenderFeatureChange(const RenderFeatures& from, const RenderFeatures& to)
{
    if (from == to)
    {
        return RenderFeatureChange::None;
    }
    if (RenderFeaturesNeedPipelines(from, to))
    {
        return RenderFeatureChange::Pipelines;
    }
    const bool motionView = (from.debugView == DebugView::Motion) != (to.debugView == DebugView::Motion);
    const bool rtView = (from.debugView == DebugView::RayTracingGeometry) != (to.debugView == DebugView::RayTracingGeometry);
    // RT 반사 (M6-4): 반사·합성 패스와 반사 텍스처 크기. 반사 보기는 덮어쓰기 패스를 더한다.
    const bool reflectionView = (from.debugView == DebugView::Reflection) != (to.debugView == DebugView::Reflection);
    const bool reflections = UsesRayTracedReflections(from) != UsesRayTracedReflections(to)
        || (UsesRayTracedReflections(to)
            && (from.reflections.resolution != to.reflections.resolution || from.reflections.composite != to.reflections.composite));
    // 반사 디노이즈 (M6-5, 결정 0047): 패스 수(해석한 모드, spatial 횟수)와 history 수명(복사 패스, transient 결과)이 그래프를 바꾼다.
    // Auto는 표본 방식으로 해석하므로 표본을 바꾸면 그래프가 바뀔 수 있다.
    const auto denoiseShape = [](const RenderFeatures& f)
    {
        const RtDenoiseMode mode = UsesReflectionDenoise(f) ? ResolveRtDenoiseMode(f.reflections) : RtDenoiseMode::Off;
        const uint32_t spatial = mode == RtDenoiseMode::Full ? f.reflections.denoise.spatialPasses : 0u;
        const uint32_t history = mode == RtDenoiseMode::Off ? 0u : static_cast<uint32_t>(f.reflections.denoise.history) + 1u;
        return static_cast<uint32_t>(mode) | (spatial << 8) | (history << 16);
    };
    const bool denoise = denoiseShape(from) != denoiseShape(to);
    if (from.renderPath != to.renderPath || from.taa.enabled != to.taa.enabled || from.motionVectors != to.motionVectors || motionView
        || from.objectMotion != to.objectMotion
        || from.shadows.cascadeCount != to.shadows.cascadeCount || from.shadows.mapSize != to.shadows.mapSize
        || from.splitBarriers != to.splitBarriers || from.rayTracing.tlas != to.rayTracing.tlas || rtView || reflectionView || reflections
        || denoise)
    {
        return RenderFeatureChange::Graph;
    }
    return RenderFeatureChange::Constants;
}

const char* RenderFeatureChangeName(RenderFeatureChange value)
{
    switch (value)
    {
    case RenderFeatureChange::None: return "none";
    case RenderFeatureChange::Constants: return "constants";
    case RenderFeatureChange::Graph: return "graph";
    case RenderFeatureChange::Pipelines: return "pipelines";
    }
    return "unknown";
}
