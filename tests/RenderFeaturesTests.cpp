// 실행 중 기능 변경의 맞추기와 분류 (M5-5, 결정 0041).
#include "Renderer/RenderFeatures.h"

#include <doctest/doctest.h>

#include <string>

TEST_CASE("NormalizeRenderFeatures keeps the defaults and fixes combinations like the command line checks")
{
    RenderFeatures defaults;
    RenderFeatures f = defaults;
    CHECK_FALSE(NormalizeRenderFeatures(f));
    CHECK(f == defaults);

    // 포워드는 디퍼드 기능을 모두 끈다.
    f.renderPath = RenderPath::Forward;
    f.debugView = DebugView::Normal;
    CHECK(NormalizeRenderFeatures(f));
    CHECK(f.debugView == DebugView::None);
    CHECK_FALSE(f.shadows.enabled);
    CHECK_FALSE(f.taa.enabled);
    CHECK(f.motionVectors == MotionVectorMode::Off);

    // 그림자 끔에서 캐스케이드 보기와 reversed-Z는 쓰지 않는다.
    f = defaults;
    f.shadows.enabled = false;
    f.debugView = DebugView::Cascade;
    f.depthMode = DepthMode::Reversed;
    CHECK(NormalizeRenderFeatures(f));
    CHECK(f.debugView == DebugView::None);
    CHECK(f.depthMode == DepthMode::Standard);
    CHECK(f.taa.enabled); // 디버그 보기가 꺼졌으므로 TAA는 남는다

    // 채널 디버그 보기는 TAA를 쓰지 않고, 모션 보기는 TAA(jitter)를 남긴다.
    f = defaults;
    f.debugView = DebugView::Normal;
    CHECK(NormalizeRenderFeatures(f));
    CHECK_FALSE(f.taa.enabled);
    f = defaults;
    f.debugView = DebugView::Motion;
    CHECK_FALSE(NormalizeRenderFeatures(f));
    CHECK(f.taa.enabled);

    // TAA나 모션 보기에 모션 벡터가 없으면 Depth.
    f = defaults;
    f.motionVectors = MotionVectorMode::Off;
    CHECK(NormalizeRenderFeatures(f));
    CHECK(f.motionVectors == MotionVectorMode::Depth);
    f.taa.enabled = false;
    f.motionVectors = MotionVectorMode::Off;
    CHECK_FALSE(NormalizeRenderFeatures(f));
    CHECK(f.motionVectors == MotionVectorMode::Off);
}

TEST_CASE("ClassifyRenderFeatureChange sorts each toggle into constants, graph or pipelines")
{
    const RenderFeatures base;
    const auto classify = [&](auto&& change)
    {
        RenderFeatures to = base;
        change(to);
        return ClassifyRenderFeatureChange(base, to);
    };

    CHECK(ClassifyRenderFeatureChange(base, base) == RenderFeatureChange::None);

    // 상수만
    CHECK(classify([](RenderFeatures& f) { f.taa.clamp = TaaClamp::None; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.taa.historyFilter = TaaHistoryFilter::Bilinear; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.taa.blend = 0.2f; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.taa.dilate = false; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.taa.jitterSamples = 16; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.debugView = DebugView::Normal; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.shadows.distance = 20.0f; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.shadows.normalOffsetTexels = 0.5f; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.taa.lumaWeight = true; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.taa.reconstruction = true; }) == RenderFeatureChange::Constants);

    // 그래프 모양
    CHECK(classify([](RenderFeatures& f) { f.taa.enabled = false; }) == RenderFeatureChange::Graph);
    CHECK(classify([](RenderFeatures& f) { f.debugView = DebugView::Motion; }) == RenderFeatureChange::Graph);
    CHECK(classify([](RenderFeatures& f) { f.splitBarriers = true; }) == RenderFeatureChange::Graph);
    CHECK(classify([](RenderFeatures& f) { f.shadows.cascadeCount = 2; }) == RenderFeatureChange::Graph);
    CHECK(classify([](RenderFeatures& f) { f.shadows.mapSize = 1024; }) == RenderFeatureChange::Graph);

    // PSO
    CHECK(classify([](RenderFeatures& f) { f.shadows.enabled = false; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.shadows.filter = ShadowFilter::Pcf5x5; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.shadows.slopeBias = 3.0f; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.motionVectors = MotionVectorMode::GBuffer; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.hdrFormat = HdrFormat::R11G11B10F; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.gbufferLayout = GBufferLayout::XyzRGB10A2; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.lightingPass = LightingPassType::Compute; }) == RenderFeatureChange::Pipelines);
    CHECK(classify([](RenderFeatures& f) { f.depthMode = DepthMode::Reversed; }) == RenderFeatureChange::Pipelines);

    // depth ↔ off는 G-buffer 타깃 수가 같아 PSO가 그대로다.
    RenderFeatures off = base;
    off.taa.enabled = false;
    RenderFeatures offNoMotion = off;
    offNoMotion.motionVectors = MotionVectorMode::Off;
    CHECK_FALSE(RenderFeaturesNeedPipelines(off, offNoMotion));
    CHECK(ClassifyRenderFeatureChange(off, offNoMotion) == RenderFeatureChange::Graph);
}

TEST_CASE("ray tracing settings: TLAS and the RT view change the graph, the update mode is a constant (M6-2)")
{
    const RenderFeatures base;
    CHECK_FALSE(base.rayTracing.tlas);
    CHECK(base.rayTracing.update == RayTracing::TlasUpdateMode::Auto);
    CHECK(base.rayTracing.rebuildInterval == 32); // M9-5, 결정 0066: 흘러가는 큐브에서 16~64가 같은 최저
    const auto classify = [&](auto change)
    {
        RenderFeatures to = base;
        change(to);
        NormalizeRenderFeatures(to);
        return ClassifyRenderFeatureChange(base, to);
    };
    CHECK(classify([](RenderFeatures& f) { f.rayTracing.tlas = true; }) == RenderFeatureChange::Graph);
    CHECK(classify([](RenderFeatures& f) { f.debugView = DebugView::RayTracingGeometry; }) == RenderFeatureChange::Graph);
    CHECK(classify([](RenderFeatures& f) { f.rayTracing.update = RayTracing::TlasUpdateMode::Refit; }) == RenderFeatureChange::Constants);
    CHECK(classify([](RenderFeatures& f) { f.rayTracing.rebuildInterval = 8; }) == RenderFeatureChange::Constants);
    // 스킨드 BLAS (M10-3, 결정 0074): 기본은 처음 빌드 뒤 늘 refit + PREFER_FAST_BUILD. 바꾸면 다음 PrepareTlas가 배치를 다시 정한다.
    CHECK(base.rayTracing.skinnedBlas.update == RayTracing::DeformingBlasUpdate::Auto);
    CHECK(base.rayTracing.skinnedBlas.rebuildInterval == 0);
    CHECK(base.rayTracing.skinnedBlas.preference == RayTracing::BlasBuildPreference::FastBuild);
    CHECK(classify([](RenderFeatures& f) { f.rayTracing.skinnedBlas.preference = RayTracing::BlasBuildPreference::FastTrace; })
        == RenderFeatureChange::Constants);

    // RT 디버그 보기는 TLAS를 켜고 TAA를 쓰지 않는다. 디퍼드가 아니면 보기를 끈다 (TLAS는 남는다).
    RenderFeatures view = base;
    view.debugView = DebugView::RayTracingGeometry;
    CHECK(NormalizeRenderFeatures(view));
    CHECK(view.rayTracing.tlas);
    CHECK_FALSE(view.taa.enabled);
    RenderFeatures forward = view;
    forward.renderPath = RenderPath::Forward;
    NormalizeRenderFeatures(forward);
    CHECK(forward.debugView == DebugView::None);
    CHECK(forward.rayTracing.tlas);

    DebugView parsed = DebugView::None;
    CHECK(ParseDebugView(L"rt-geometry", parsed));
    CHECK(parsed == DebugView::RayTracingGeometry);
    CHECK(std::string(DebugViewName(DebugView::RayTracingGeometry)) == "rt-geometry");
}

TEST_CASE("RT shadow settings: the method and pass need pipelines and turn on the TLAS, the ray options are constants (M6-3)")
{
    const RenderFeatures base;
    CHECK(base.shadows.method == ShadowMethod::Cascaded);
    CHECK_FALSE(UsesRayTracedShadows(base));
    const auto classify = [](const RenderFeatures& from, auto change)
    {
        RenderFeatures to = from;
        change(to);
        NormalizeRenderFeatures(to);
        return ClassifyRenderFeatureChange(from, to);
    };
    CHECK(classify(base, [](RenderFeatures& f) { f.shadows.method = ShadowMethod::RayTraced; }) == RenderFeatureChange::Pipelines);

    // RT 섀도우는 TLAS를 켜고 캐스케이드 보기를 섀도우 보기로 바꾼다.
    RenderFeatures rt = base;
    rt.shadows.method = ShadowMethod::RayTraced;
    rt.debugView = DebugView::Cascade;
    CHECK(NormalizeRenderFeatures(rt));
    CHECK(UsesRayTracedShadows(rt));
    CHECK(rt.rayTracing.tlas);
    CHECK(rt.debugView == DebugView::Shadow);
    rt.debugView = DebugView::None;
    rt.taa.enabled = true;
    CHECK_FALSE(NormalizeRenderFeatures(rt));

    // 패스 위치는 PSO, 광선 옵션은 상수다.
    CHECK(classify(rt, [](RenderFeatures& f) { f.shadows.rt.pass = RtShadowPass::Inline; }) == RenderFeatureChange::Pipelines);
    CHECK(classify(rt, [](RenderFeatures& f) { f.shadows.rt.alphaTest = false; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.shadows.rt.cull = RtShadowCull::Back; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.shadows.rt.coneAngleDegrees = 0.27f; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.shadows.rt.normalOffsetPixels = 2.0f; }) == RenderFeatureChange::Constants);
    // CSM에서는 RT 패스 위치를 바꿔도 PSO가 같다.
    CHECK(classify(base, [](RenderFeatures& f) { f.shadows.rt.pass = RtShadowPass::Inline; }) == RenderFeatureChange::Constants);

    // 그림자 끔이나 포워드면 RT 섀도우를 쓰지 않는다 (TLAS는 켜지 않는다).
    RenderFeatures off = base;
    off.shadows.method = ShadowMethod::RayTraced;
    off.shadows.enabled = false;
    NormalizeRenderFeatures(off);
    CHECK_FALSE(UsesRayTracedShadows(off));
    CHECK_FALSE(off.rayTracing.tlas);
    RenderFeatures forward = base;
    forward.shadows.method = ShadowMethod::RayTraced;
    forward.renderPath = RenderPath::Forward;
    NormalizeRenderFeatures(forward);
    CHECK_FALSE(UsesRayTracedShadows(forward));
    CHECK_FALSE(forward.rayTracing.tlas);
    // RT에서 그림자를 끄는 것은 PSO 변경이다 (RT PSO가 빠진다).
    CHECK(classify(rt, [](RenderFeatures& f) { f.shadows.enabled = false; }) == RenderFeatureChange::Pipelines);
}

TEST_CASE("RT shadow names parse back (M6-3)")
{
    ShadowMethod method = ShadowMethod::Cascaded;
    CHECK(ParseShadowMethod(L"rt", method));
    CHECK(method == ShadowMethod::RayTraced);
    CHECK(std::string(ShadowMethodName(ShadowMethod::Cascaded)) == "csm");
    CHECK_FALSE(ParseShadowMethod(L"raytraced", method));
    RtShadowPass pass = RtShadowPass::Mask;
    CHECK(ParseRtShadowPass(L"inline", pass));
    CHECK(pass == RtShadowPass::Inline);
    CHECK(std::string(RtShadowPassName(RtShadowPass::Mask)) == "mask");
    RtShadowCull cull = RtShadowCull::None;
    CHECK(ParseRtShadowCull(L"front", cull));
    CHECK(cull == RtShadowCull::Front);
    CHECK(std::string(RtShadowCullName(RtShadowCull::Back)) == "back");
    CHECK_FALSE(ParseRtShadowCull(L"both", cull));
}

TEST_CASE("RT reflection settings: on/off changes the lighting PSO, resolution changes the graph, the ray options are constants (M6-4)")
{
    const RenderFeatures base;
    CHECK(base.reflections.method == ReflectionMethod::Off);
    CHECK_FALSE(UsesRayTracedReflections(base));
    CHECK_FALSE(UsesLightingReflectionComposite(base));
    CHECK(base.reflections.composite == RtReflectionComposite::Lighting);
    const auto classify = [](const RenderFeatures& from, auto change)
    {
        RenderFeatures to = from;
        change(to);
        NormalizeRenderFeatures(to);
        return ClassifyRenderFeatureChange(from, to);
    };

    // RT 반사는 TLAS를 켠다. 반사 보기는 RT 반사가 없으면 none으로 돌아간다.
    RenderFeatures rt = base;
    rt.reflections.method = ReflectionMethod::RayTraced;
    CHECK(NormalizeRenderFeatures(rt));
    CHECK(UsesRayTracedReflections(rt));
    CHECK(rt.rayTracing.tlas);
    CHECK_FALSE(NormalizeRenderFeatures(rt));
    RenderFeatures view = base;
    view.debugView = DebugView::Reflection;
    CHECK(NormalizeRenderFeatures(view));
    CHECK(view.debugView == DebugView::None);

    // 기본(라이팅 안 합성)에서 켬/끔은 라이팅 PSO가 바뀐다. 합성 패스(비교용)면 켬/끔은 그래프 변경이다 (합성 PSO는 초기화 때 만든다).
    CHECK(UsesLightingReflectionComposite(rt));
    CHECK(classify(base, [](RenderFeatures& f) { f.reflections.method = ReflectionMethod::RayTraced; }) == RenderFeatureChange::Pipelines);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.method = ReflectionMethod::Off; }) == RenderFeatureChange::Pipelines);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.resolution = RtReflectionResolution::Half; }) == RenderFeatureChange::Graph);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.composite = RtReflectionComposite::Pass; }) == RenderFeatureChange::Pipelines);
    CHECK(classify(rt, [](RenderFeatures& f) { f.debugView = DebugView::Reflection; }) == RenderFeatureChange::Graph);
    RenderFeatures pass = rt;
    pass.reflections.composite = RtReflectionComposite::Pass;
    CHECK_FALSE(UsesLightingReflectionComposite(pass));
    CHECK(classify(pass, [](RenderFeatures& f) { f.reflections.method = ReflectionMethod::Off; }) == RenderFeatureChange::Graph);
    CHECK(classify(pass, [](RenderFeatures& f) { f.reflections.resolution = RtReflectionResolution::Half; }) == RenderFeatureChange::Graph);

    // 광선 옵션은 상수다. 표본 방식은 디노이즈 auto(M6-5)가 따라 켜지므로 그래프 변경이다 (디노이즈를 고정하면 상수).
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.sampling = RtReflectionSampling::Ggx; }) == RenderFeatureChange::Graph);
    RenderFeatures rtNoDenoise = rt;
    rtNoDenoise.reflections.denoise.mode = RtDenoiseMode::Off;
    CHECK(classify(rtNoDenoise, [](RenderFeatures& f) { f.reflections.sampling = RtReflectionSampling::Ggx; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.maxRoughness = 0.8f; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.roughnessFade = 0.2f; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.mip = RtReflectionMip::Zero; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.hitShadows = false; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.alphaTest = false; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.normalOffsetPixels = 2.0f; }) == RenderFeatureChange::Constants);
    CHECK(classify(rt, [](RenderFeatures& f) { f.reflections.materialOverride = RtReflectionOverride::Floor; }) == RenderFeatureChange::Constants);

    // 반사가 꺼져 있으면 해상도·합성 자리를 바꿔도 그래프와 PSO가 같다.
    CHECK(classify(base, [](RenderFeatures& f) { f.reflections.resolution = RtReflectionResolution::Half; }) == RenderFeatureChange::Constants);
    CHECK(classify(base, [](RenderFeatures& f) { f.reflections.composite = RtReflectionComposite::Pass; }) == RenderFeatureChange::Constants);

    // 포워드면 RT 반사를 쓰지 않는다 (TLAS는 켜지 않는다).
    RenderFeatures forward = base;
    forward.reflections.method = ReflectionMethod::RayTraced;
    forward.renderPath = RenderPath::Forward;
    NormalizeRenderFeatures(forward);
    CHECK_FALSE(UsesRayTracedReflections(forward));
    CHECK_FALSE(forward.rayTracing.tlas);

    // RT 섀도우와 같이 켤 수 있다.
    RenderFeatures both = rt;
    both.shadows.method = ShadowMethod::RayTraced;
    CHECK_FALSE(NormalizeRenderFeatures(both));
    CHECK(UsesRayTracedShadows(both));
    CHECK(UsesRayTracedReflections(both));
}

TEST_CASE("RT reflection names parse back (M6-4)")
{
    ReflectionMethod method = ReflectionMethod::Off;
    CHECK(ParseReflectionMethod(L"rt", method));
    CHECK(method == ReflectionMethod::RayTraced);
    CHECK(std::string(ReflectionMethodName(ReflectionMethod::Off)) == "off");
    CHECK_FALSE(ParseReflectionMethod(L"ssr", method));
    RtReflectionResolution resolution = RtReflectionResolution::Full;
    CHECK(ParseRtReflectionResolution(L"half", resolution));
    CHECK(resolution == RtReflectionResolution::Half);
    RtReflectionSampling sampling = RtReflectionSampling::Mirror;
    CHECK(ParseRtReflectionSampling(L"ggx", sampling));
    CHECK(sampling == RtReflectionSampling::Ggx);
    RtReflectionMip mip = RtReflectionMip::RayCone;
    CHECK(ParseRtReflectionMip(L"zero", mip));
    CHECK(mip == RtReflectionMip::Zero);
    CHECK(std::string(RtReflectionMipName(RtReflectionMip::RayCone)) == "cone");
    RtReflectionComposite composite = RtReflectionComposite::Pass;
    CHECK(ParseRtReflectionComposite(L"lighting", composite));
    CHECK(composite == RtReflectionComposite::Lighting);
    RtReflectionOverride materialOverride = RtReflectionOverride::None;
    CHECK(ParseRtReflectionOverride(L"floor", materialOverride));
    CHECK(materialOverride == RtReflectionOverride::Floor);
    CHECK(std::string(RtReflectionOverrideName(RtReflectionOverride::All)) == "all");
    DebugView debugView = DebugView::None;
    CHECK(ParseDebugView(L"reflection", debugView));
    CHECK(debugView == DebugView::Reflection);
}

TEST_CASE("RT reflection denoise: auto follows the sampling, mode/history/spatial passes change the graph, the rest are constants (M6-5)")
{
    const auto classify = [](const RenderFeatures& from, auto change)
    {
        RenderFeatures to = from;
        change(to);
        NormalizeRenderFeatures(to);
        return ClassifyRenderFeatureChange(from, to);
    };
    RenderFeatures mirror;
    mirror.reflections.method = ReflectionMethod::RayTraced;
    NormalizeRenderFeatures(mirror);
    CHECK(mirror.reflections.denoise.mode == RtDenoiseMode::Auto);
    CHECK(ResolveRtDenoiseMode(mirror.reflections) == RtDenoiseMode::Off);
    CHECK_FALSE(UsesReflectionDenoise(mirror));
    RenderFeatures ggx = mirror;
    ggx.reflections.sampling = RtReflectionSampling::Ggx;
    CHECK(ResolveRtDenoiseMode(ggx.reflections) == RtDenoiseMode::Full);
    CHECK(UsesReflectionDenoise(ggx));

    // 반사가 꺼져 있으면 디노이즈 설정은 그래프를 바꾸지 않는다.
    RenderFeatures off;
    off.reflections.sampling = RtReflectionSampling::Ggx;
    CHECK_FALSE(UsesReflectionDenoise(off));
    CHECK(classify(off, [](RenderFeatures& f) { f.reflections.denoise.mode = RtDenoiseMode::Temporal; }) == RenderFeatureChange::Constants);

    // 패스 모양: 모드, history 수명, spatial 반복 수.
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.mode = RtDenoiseMode::Off; }) == RenderFeatureChange::Graph);
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.mode = RtDenoiseMode::Temporal; }) == RenderFeatureChange::Graph);
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.mode = RtDenoiseMode::Full; }) == RenderFeatureChange::Constants);
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.history = RtDenoiseHistory::Copy; }) == RenderFeatureChange::Graph);
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.spatialPasses = 3; }) == RenderFeatureChange::Graph);
    // 상수: reprojection, 누적 길이, clamp.
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.reprojection = RtDenoiseReprojection::Surface; }) == RenderFeatureChange::Constants);
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.maxHistoryFrames = 4; }) == RenderFeatureChange::Constants);
    CHECK(classify(ggx, [](RenderFeatures& f) { f.reflections.denoise.clamp = false; }) == RenderFeatureChange::Constants);
    // temporal이면 spatial 반복 수는 쓰지 않는다.
    RenderFeatures temporal = ggx;
    temporal.reflections.denoise.mode = RtDenoiseMode::Temporal;
    CHECK(classify(temporal, [](RenderFeatures& f) { f.reflections.denoise.spatialPasses = 4; }) == RenderFeatureChange::Constants);
    // 거울 표본에서도 디노이즈를 명시하면 켤 수 있다.
    CHECK(classify(mirror, [](RenderFeatures& f) { f.reflections.denoise.mode = RtDenoiseMode::Temporal; }) == RenderFeatureChange::Graph);
}

TEST_CASE("RT reflection denoise names parse back (M6-5)")
{
    RtDenoiseMode mode = RtDenoiseMode::Auto;
    CHECK(ParseRtDenoiseMode(L"full", mode));
    CHECK(mode == RtDenoiseMode::Full);
    CHECK(ParseRtDenoiseMode(L"temporal", mode));
    CHECK(mode == RtDenoiseMode::Temporal);
    CHECK_FALSE(ParseRtDenoiseMode(L"svgf", mode));
    CHECK(std::string(RtDenoiseModeName(RtDenoiseMode::Auto)) == "auto");
    RtDenoiseReprojection reprojection = RtDenoiseReprojection::HitDistance;
    CHECK(ParseRtDenoiseReprojection(L"surface", reprojection));
    CHECK(reprojection == RtDenoiseReprojection::Surface);
    CHECK(std::string(RtDenoiseReprojectionName(RtDenoiseReprojection::HitDistance)) == "hit");
    RtDenoiseHistory history = RtDenoiseHistory::Pair;
    CHECK(ParseRtDenoiseHistory(L"copy", history));
    CHECK(history == RtDenoiseHistory::Copy);
    CHECK(std::string(RtDenoiseHistoryName(RtDenoiseHistory::Pair)) == "pair");
}
