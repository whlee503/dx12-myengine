// --feature-cycle의 변형: 단계마다 시작 설정에 변형 하나를 더하고 이름을 돌려준다 (ApplyFeatureVariant) (결정 0048, 0041).

#include "App/MainInternal.h"

#include "Renderer/RenderFeatures.h"

#include <cstdint>

namespace MainInternal
{
    // --feature-cycle의 변형 (M5-5, 결정 0041). 단계 k가 짝수면 시작 설정에 변형 k/2를 더하고, 홀수면 시작 설정으로 돌아온다.
    // 그래서 모든 변경이 "시작 → 변형"과 "변형 → 시작" 두 방향으로 지나간다. 이름은 로그용.
    // 12~14는 M6-2 (TLAS). BLAS가 없으면(--rt-blas off) 렌더러가 TLAS 없이 그린다.
    // 15~17은 M6-3 (RT 섀도우, 결정 0045). BLAS가 없으면 렌더러가 CSM으로 그린다. 15를 --feature-cycle-variant로 쓰면 CSM 대 RT
    // 같은 실행 안 A/B가 된다.
    // 18~24는 M6-4 (RT 반사, 결정 0046). BLAS가 없으면 렌더러가 반사 없이 그린다. 18은 반사 켬/끔, 19~23은 반사를 켠 채 한 축씩
    // 뒤집어 같은 실행 안 A/B를 잰다.
    // 25~29는 M6-5 (반사 디노이즈, 결정 0047). 모두 GGX 반사를 켠다 (디노이즈 auto가 full이 된다). 25는 디노이즈 켬/끔,
    // 26~28은 한 축씩 뒤집고 29는 상수 묶음이다.
    // 30은 M6-6 (RT 전체 켬/끔). 시작 설정이 RT 섀도우 + RT 반사이면 둘을 CSM + 반사 없음으로, 아니면 둘 다 RT로 뒤집는다.
    // TLAS 하나만 끄면 RT 섀도우가 TLAS를 다시 켜므로(Normalize) 둘을 함께 뒤집어야 같은 실행 안 A/B가 된다.
    // 31은 M9-1 (오브젝트 모션, 결정 0051). 동적 프록시가 없으면 ObjectMotion 패스가 없으므로 그래프만 다시 만든다.
    constexpr uint32_t kFeatureVariantCount = 32;

    const char* ApplyFeatureVariant(RenderFeatures& f, uint32_t variant)
    {
        switch (variant % kFeatureVariantCount)
        {
        case 0: f.taa.enabled = false; return "TAA off";
        case 1:
            f.taa.clamp = TaaClamp::None;
            f.taa.historyFilter = TaaHistoryFilter::Bilinear;
            f.taa.blend = 0.25f;
            f.taa.dilate = false;
            f.taa.jitterSamples = 16;
            return "TAA constants (clamp none, bilinear, blend 0.25, dilate off, jitter 16)";
        case 2: f.shadows.enabled = false; return "shadows off";
        case 3: f.shadows.filter = ShadowFilter::Pcf5x5; return "PCF 5x5";
        case 4: f.shadows.filter = ShadowFilter::Hardware2x2; return "PCF 1";
        case 5: f.motionVectors = MotionVectorMode::GBuffer; return "motion vectors gbuffer";
        case 6: f.hdrFormat = HdrFormat::R11G11B10F; return "HDR r11g11b10f";
        case 7: f.debugView = DebugView::Normal; return "debug view normal";
        case 8: f.debugView = DebugView::Cascade; return "debug view cascade";
        case 9: f.debugView = DebugView::Motion; return "debug view motion";
        case 10: f.splitBarriers = !f.splitBarriers; return "split barriers flipped";
        case 11:
            f.splitBarriers = !f.splitBarriers;
            f.taa.enabled = false;
            f.shadows.enabled = false;
            f.motionVectors = MotionVectorMode::GBuffer;
            f.hdrFormat = HdrFormat::R11G11B10F;
            return "combined (split flipped, TAA off, shadows off, motion gbuffer, r11g11b10f)";
        case 12: f.rayTracing.tlas = !f.rayTracing.tlas; return "TLAS flipped";
        case 13: f.debugView = DebugView::RayTracingGeometry; return "debug view rt-geometry";
        case 14:
            f.rayTracing.tlas = true;
            f.rayTracing.update = f.rayTracing.update == RayTracing::TlasUpdateMode::Refit
                ? RayTracing::TlasUpdateMode::Rebuild : RayTracing::TlasUpdateMode::Refit;
            return "TLAS on, update mode flipped (refit / rebuild)";
        case 15:
            f.shadows.method = f.shadows.method == ShadowMethod::RayTraced ? ShadowMethod::Cascaded : ShadowMethod::RayTraced;
            return "shadow method flipped (csm / rt)";
        case 16:
            f.shadows.method = ShadowMethod::RayTraced;
            f.shadows.rt.pass = f.shadows.rt.pass == RtShadowPass::Inline ? RtShadowPass::Mask : RtShadowPass::Inline;
            return "RT shadows, pass flipped (mask / inline)";
        case 17:
            f.shadows.method = ShadowMethod::RayTraced;
            f.shadows.rt.alphaTest = !f.shadows.rt.alphaTest;
            f.shadows.rt.cull = RtShadowCull::Back;
            f.shadows.rt.coneAngleDegrees = 0.5f;
            f.debugView = DebugView::Shadow;
            return "RT shadows constants (alpha test flipped, cull back, cone 0.5 deg, shadow view)";
        case 18:
            f.reflections.method = f.reflections.method == ReflectionMethod::RayTraced ? ReflectionMethod::Off : ReflectionMethod::RayTraced;
            return "reflections flipped (off / rt)";
        case 19:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.resolution = f.reflections.resolution == RtReflectionResolution::Half
                ? RtReflectionResolution::Full : RtReflectionResolution::Half;
            return "RT reflections, resolution flipped (full / half)";
        case 20:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.sampling = f.reflections.sampling == RtReflectionSampling::Ggx ? RtReflectionSampling::Mirror : RtReflectionSampling::Ggx;
            return "RT reflections, sampling flipped (mirror / ggx)";
        case 21:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.composite = f.reflections.composite == RtReflectionComposite::Lighting
                ? RtReflectionComposite::Pass : RtReflectionComposite::Lighting;
            return "RT reflections, composite flipped (lighting / pass)";
        case 22:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.hitShadows = !f.reflections.hitShadows;
            return "RT reflections, hit shadows flipped";
        case 23:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.mip = f.reflections.mip == RtReflectionMip::RayCone ? RtReflectionMip::Zero : RtReflectionMip::RayCone;
            return "RT reflections, mip flipped (zero / cone)";
        case 24:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.alphaTest = !f.reflections.alphaTest;
            f.reflections.materialOverride = RtReflectionOverride::Floor;
            f.reflections.normalOffsetPixels = 2.0f;
            f.reflections.maxRoughness = 0.8f;
            f.debugView = DebugView::Reflection;
            return "RT reflections constants (alpha test flipped, floor override, offset 2 px, max roughness 0.8, reflection view)";
        case 25:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.sampling = RtReflectionSampling::Ggx;
            f.reflections.denoise.mode = ResolveRtDenoiseMode(f.reflections) == RtDenoiseMode::Off ? RtDenoiseMode::Full : RtDenoiseMode::Off;
            return "RT reflections ggx, denoise flipped (off / full)";
        case 26:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.sampling = RtReflectionSampling::Ggx;
            f.reflections.denoise.reprojection = f.reflections.denoise.reprojection == RtDenoiseReprojection::HitDistance
                ? RtDenoiseReprojection::Surface : RtDenoiseReprojection::HitDistance;
            return "RT reflections ggx, denoise reprojection flipped (surface / hit)";
        case 27:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.sampling = RtReflectionSampling::Ggx;
            f.reflections.denoise.history = f.reflections.denoise.history == RtDenoiseHistory::Pair ? RtDenoiseHistory::Copy : RtDenoiseHistory::Pair;
            return "RT reflections ggx, denoise history flipped (pair / copy)";
        case 28:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.sampling = RtReflectionSampling::Ggx;
            f.reflections.denoise.mode = ResolveRtDenoiseMode(f.reflections) == RtDenoiseMode::Temporal ? RtDenoiseMode::Full : RtDenoiseMode::Temporal;
            return "RT reflections ggx, denoise flipped (temporal / full)";
        case 30:
        {
            const bool toOff = f.shadows.method == ShadowMethod::RayTraced && f.reflections.method == ReflectionMethod::RayTraced;
            f.shadows.method = toOff ? ShadowMethod::Cascaded : ShadowMethod::RayTraced;
            f.reflections.method = toOff ? ReflectionMethod::Off : ReflectionMethod::RayTraced;
            return "RT shadows and RT reflections flipped together (rt / csm + no reflections)";
        }
        case 31: f.objectMotion = !f.objectMotion; return "object motion flipped";
        default:
            f.reflections.method = ReflectionMethod::RayTraced;
            f.reflections.sampling = RtReflectionSampling::Ggx;
            f.reflections.denoise.maxHistoryFrames = 24;
            f.reflections.denoise.clamp = !f.reflections.denoise.clamp;
            f.debugView = DebugView::Reflection;
            return "RT reflections ggx, denoise constants (history 24 frames, clamp flipped, reflection view)";
        }
    }
}
