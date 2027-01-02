// StockingOilStandalone - 100% Independent D3D11 Pixel Shader Overlay
// Works on Vanilla Skyrim SE/AE, ENB, Community Shaders, and Open Shaders!
// Reads Skyrim's native BSLightingShader VS output (TEXCOORD0..3, POSITION1),
// native textures (t0=Diffuse, t1=Normal), and native PerGeometry cb2 (DirLight, Ambient, PointLights).

Texture2D<float4> TexColorSampler      : register(t0);
Texture2D<float4> TexNormalSampler     : register(t1);
Texture2D<float4> TexShadowMaskSampler : register(t14);
Texture2D<float4> TexExtNormalSampler  : register(t15);

SamplerState SampColorSampler     : register(s0);
SamplerState SampNormalSampler    : register(s1);
SamplerState SampExtNormalSampler : register(s15);

// Native Skyrim SE/AE BSLightingShader PerGeometry constant buffer (bound by game engine)
cbuffer PerGeometry : register(b2)
{
    float3 DirLightDirection                  : packoffset(c0);
    float3 DirLightColor                      : packoffset(c1);
    float4 ShadowLightMaskSelect              : packoffset(c2);
    float4 MaterialData                       : packoffset(c3);
    float  AlphaTestRef                       : packoffset(c4);
    float3 EmitColor                          : packoffset(c4.y);
    float4 ProjectedUVParams                  : packoffset(c6);
    float4 SSRParams                          : packoffset(c7);
    float4 WorldMapOverlayParametersPS        : packoffset(c8);
    float4 ProjectedUVParams2                 : packoffset(c9);
    float4 ProjectedUVParams3                 : packoffset(c10);
    row_major float3x4 DirectionalAmbient     : packoffset(c11);
    float4 AmbientSpecularTintAndFresnelPower : packoffset(c14);
    float4 PointLightPosition[7]              : packoffset(c15);
    float4 PointLightColor[7]                 : packoffset(c22);
    float2 NumLightNumShadowLight             : packoffset(c29);
};

// Bound by StockingOilStandalone.dll in DrawIndexed overlay pass
cbuffer StockingOilCB : register(b13)
{
    float4 OilSurface;         // x=Enabled, y=NormalStrength, z=BaseGain, w=OpacityExponent
    float4 OilLobes;           // x=FineWeight, y=FineRoughness, z=BroadRoughness, w=Anisotropy
    float4 OilOptics;          // x=NativeSpecular(F0), y=Smoothness, z=FiberRotationRad, w=SpecularGain
    float4 OilFinish;          // x=FineReflectionGain, y=BroadReflectionGain, z=BlackDye, w=EnvironmentGain
    float4 OilFabric;          // x=AlphaReflectionPower, y=AlphaReflectionInfluence, z=SpecularAA, w=SuppressEmission
    float4 OilAngleOpacity;    // x=EdgeOpacityStrength, y=EdgeOpacityPower, z=EdgeOpacityMaxPath, w=FrontOpacityScale
    float4 OilOpacityControl;  // x=FresnelOpacity, y=FresnelBaseOpacity, z=HighlightAmount, w=TimeSec
    float4 OilReserved;        // x=IsModelSpaceNormal (1.0 if MSN), y=TintPreserve, z=WeaveStrength, w=WeaveScale
    float4 OilDyeColor;        // rgb=Custom Dye Color (default 0,0,0 = pure black)
    float4 OilExtNormal;       // x=ExtNormalStrength, y=ExtNormalTiling, z=ExtNormalFlipY, w=HasExtNormal
};

struct PS_INPUT
{
    float4 Position      : SV_POSITION0;
    float2 TexCoord0     : TEXCOORD0;
    float3 TBN0          : TEXCOORD1;
    float3 TBN1          : TEXCOORD2;
    float3 TBN2          : TEXCOORD3;
    float4 WorldPosition : POSITION1;
};

static const float PI = 3.14159265359;

float3 SafeNormalize(float3 v, float3 fallback)
{
    float lenSq = dot(v, v);
    return (lenSq > 1e-10 && lenSq < 1e20) ? (v * rsqrt(lenSq)) : fallback;
}

float EvalAnisoGGX(float NdotH, float TdotH, float BdotH, float NdotV, float TdotV, float BdotV, float NdotL, float TdotL, float BdotL, float2 aXY)
{
    float2 hScaled = float2(TdotH, BdotH) / aXY;
    float denom = NdotH * NdotH + dot(hScaled, hScaled);
    float D = 1.0 / max(PI * aXY.x * aXY.y * denom * denom, 1e-6);

    float lambdaV = NdotL * length(float3(TdotV * aXY.x, BdotV * aXY.y, NdotV));
    float lambdaL = NdotV * length(float3(TdotL * aXY.x, BdotL * aXY.y, NdotL));
    float V = 0.5 / max(lambdaV + lambdaL, 1e-6);

    return D * V;
}

float3 EvaluateDirectSpecular(
    float3 N, float3 T_rot, float3 B_rot, float2 specAAVar,
    float3 V, float3 L, float3 lightColor, float rawAlpha)
{
    float NdotV = dot(N, V);
    float NdotL = dot(N, L);
    if (NdotV <= 1e-4 || NdotL <= 1e-4) {
        return 0.0.xxx;
    }

    float3 H = SafeNormalize(L + V, N);
    float NdotH = saturate(dot(N, H));
    float TdotH = dot(T_rot, H);
    float BdotH = dot(B_rot, H);

    float TdotV = dot(T_rot, V);
    float BdotV = dot(B_rot, V);
    float TdotL = dot(T_rot, L);
    float BdotL = dot(B_rot, L);

    float rFine  = clamp(OilLobes.y, 0.055, 1.0);
    float rBroad = clamp(OilLobes.z, 0.055, 1.0);
    float aniso  = clamp(OilLobes.w, -0.98, 0.98);

    float aBroad = rBroad * rBroad;
    float2 aBroadXY = min(sqrt(aBroad * aBroad + specAAVar), 1.0);

    float aFine = rFine * rFine;
    float2 aFineRaw = max(aFine * float2(1.0 + aniso, 1.0 - aniso), 0.02);
    float2 aFineXY = min(sqrt(aFineRaw * aFineRaw + specAAVar), 1.0);

    float broadDV = EvalAnisoGGX(NdotH, TdotH, BdotH, NdotV, TdotV, BdotV, NdotL, TdotL, BdotL, aBroadXY);
    float fineDV  = EvalAnisoGGX(NdotH, TdotH, BdotH, NdotV, TdotV, BdotV, NdotL, TdotL, BdotL, aFineXY);

    float VdotH = saturate(dot(V, H));
    float om = 1.0 - VdotH;
    float om2 = om * om;
    float F0 = saturate(OilOptics.x);
    float F = F0 + (1.0 - F0) * (om2 * om2 * om);

    float fineWeight = saturate(OilLobes.x);
    float broadGain  = max(OilFinish.y, 0.0);
    float fineGain   = max(OilFinish.x, 0.0);
    float specGain   = max(OilOptics.w, 0.0);

    float aPow  = max(OilFabric.x, 0.05);
    float aInfl = saturate(OilFabric.y);
    float alphaMask = lerp(1.0, pow(saturate(rawAlpha), aPow), aInfl);

    float lobeSum = broadDV * (1.0 - fineWeight) * broadGain + fineDV * fineWeight * fineGain;
    float specScalar = lobeSum * F * NdotL * specGain * alphaMask * 2.0;

    return max(lightColor, 0.0.xxx) * specScalar;
}

float3 EvaluateAmbientSheen(
    float3 N, float3 T_rot, float3 B_rot, float3 V,
    float3 ambientColor, float rawAlpha)
{
    float NdotV = saturate(dot(N, V));
    float3 softL = SafeNormalize(V + float3(0.0, 0.0, 0.35), V);
    float3 H = SafeNormalize(softL + V, N);

    float NdotH = saturate(dot(N, H));
    float TdotH = dot(T_rot, H);
    float BdotH = dot(B_rot, H);

    float rFine = clamp(OilLobes.y, 0.055, 1.0);
    float aniso = clamp(OilLobes.w, -0.98, 0.98);
    float aFine = rFine * rFine;
    float2 aXY  = max(aFine * float2(1.0 + aniso, 1.0 - aniso), 0.04);

    float2 hScaled = float2(TdotH, BdotH) / aXY;
    float denom = NdotH * NdotH + dot(hScaled, hScaled);
    float finePeak = saturate(1.0 / max(denom * denom * 8.0, 1.0));

    float rBroad = clamp(OilLobes.z, 0.055, 1.0);
    float broadPeak = pow(NdotH, lerp(24.0, 3.0, rBroad));

    float om = 1.0 - NdotV;
    float F0 = saturate(OilOptics.x);
    float fresnel = F0 + (1.0 - F0) * (om * om * om * om * om);

    float fineWeight = saturate(OilLobes.x);
    float fineGain   = max(OilFinish.x, 0.0);
    float broadGain  = max(OilFinish.y, 0.0);
    float envGain    = max(OilFinish.w, 0.0);
    float specGain   = max(OilOptics.w, 0.0);

    float aPow  = max(OilFabric.x, 0.05);
    float aInfl = saturate(OilFabric.y);
    float alphaMask = lerp(1.0, pow(saturate(rawAlpha), aPow), aInfl);

    float sheen = (finePeak * fineWeight * fineGain * 1.15 + broadPeak * (1.0 - fineWeight) * broadGain * 0.55)
        * (0.45 + fresnel * 3.5) * envGain * specGain * alphaMask;

    // Keep ambient sheen grounded to actual scene brightness (tiny 0.02 floor prevents NaN/zero issues)
    float3 baseAmb = max(ambientColor, 0.02.xxx);
    return baseAmb * sheen;
}

// Premultiplied-style output for BlendState:
//   FinalColor = out.rgb + DestColor * (1.0 - out.a)
float4 main(PS_INPUT input) : SV_Target0
{
    float4 diffuse = TexColorSampler.Sample(SampColorSampler, input.TexCoord0);
    if (diffuse.a < 0.02) {
        discard;
    }

    // Hover cyan highlight mode
    if (OilOpacityControl.z > 0.01) {
        float pulse = (0.45 + 0.35 * sin(OilOpacityControl.w * 6.5)) * OilOpacityControl.z;
        float3 tint = float3(0.08, 0.95, 1.0);
        return float4(tint * pulse, pulse);
    }

    if (OilSurface.x < 0.5) {
        discard;
    }

    float3 V = SafeNormalize(-input.WorldPosition.xyz, float3(0.0, 1.0, 0.0));

    float3x3 tbn   = float3x3(input.TBN0, input.TBN1, input.TBN2);
    float3x3 tbnTr = transpose(tbn);
    float3 rawT    = SafeNormalize(tbnTr[0], float3(1.0, 0.0, 0.0));
    float3 geoN    = SafeNormalize(tbnTr[2], float3(0.0, 0.0, 1.0));

    // Reconstruct world normal (handles both tangent-space garments and model-space body/SlaveTats overlays)
    float3 N = geoN;
    if (OilReserved.x < 0.5) {
        float4 rawNormSample = TexNormalSampler.Sample(SampNormalSampler, input.TexCoord0);
        float3 tsN = rawNormSample.xyz * 2.0 - 1.0;
        float3 mappedN = SafeNormalize(mul(tbn, tsN), geoN);
        N = SafeNormalize(lerp(geoN, mappedN, saturate(OilSurface.y)), geoN);
    } else {
        // SKINNED + MODELSPACENORMALS (CBBE/3BA body & SlaveTats Body [Ovl0]):
        // tbn is boneRSMatrix; TexNormalSampler stores model-space normals in .xzy swizzle!
        float3 dp1 = ddx(input.WorldPosition.xyz);
        float3 dp2 = ddy(input.WorldPosition.xyz);
        float3 faceN = SafeNormalize(cross(dp1, dp2), geoN);

        uint nmW = 0, nmH = 0;
        TexNormalSampler.GetDimensions(nmW, nmH);
        if (nmW > 1 && nmH > 1) {
            float4 rawNormSample = TexNormalSampler.Sample(SampNormalSampler, input.TexCoord0);
            float3 msn = rawNormSample.xzy * 2.0 - 1.0;
            float3 msnWorld = SafeNormalize(mul(tbn, msn), faceN);
            N = msnWorld;
            geoN = msnWorld;
        } else {
            N = faceN;
            geoN = faceN;
        }

        // Derive smooth horizontal tangent from interpolated bone up-axis & smooth MSN normal
        // (avoids flat-triangle ddx/ddy faceting when anisotropy is high on SlaveTats overlays)
        float3 boneUp   = SafeNormalize(mul(tbn, float3(0.0, 0.0, 1.0)), float3(0.0, 0.0, 1.0));
        float3 boneSide = SafeNormalize(mul(tbn, float3(1.0, 0.0, 0.0)), float3(1.0, 0.0, 0.0));
        rawT = (abs(dot(N, boneUp)) < 0.96) ? SafeNormalize(cross(N, boneUp), boneSide) : boneSide;
    }

    // Ensure normal faces camera for double-sided cloth/skirts
    if (dot(N, V) < 0.0) {
        N = -N;
        geoN = -geoN;
    }

    // Surface tangent/bitangent frame
    float3 fallbackAxis = (abs(N.z) < 0.999) ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.0, 1.0);
    float3 fallbackT    = SafeNormalize(cross(fallbackAxis, N), float3(1.0, 0.0, 0.0));
    float3 T0           = SafeNormalize(rawT - N * dot(rawT, N), fallbackT);
    float3 B0           = SafeNormalize(cross(N, T0), float3(0.0, 1.0, 0.0));

    // Optional External Fabric Normal Map overlay (t15/s15, mipmapped & wrap-tiled)
    bool normalPerturbed = false;
    if (OilExtNormal.w > 0.5 && OilExtNormal.x > 0.001) {
        float3 extN = TexExtNormalSampler.Sample(SampExtNormalSampler, input.TexCoord0 * max(OilExtNormal.y, 1.0)).xyz * 2.0 - 1.0;
        if (OilExtNormal.z > 0.5) {
            extN.y = -extN.y;
        }
        float extStr = saturate(OilExtNormal.x) * 0.85;
        N = SafeNormalize(N + (T0 * extN.x + B0 * extN.y) * extStr, N);
        normalPerturbed = true;
    }

    // Optional Procedural Nylon Micro-Weave (distance-antialiased via fwidth to prevent moire)
    if (OilReserved.z > 0.001) {
        float2 wUV   = input.TexCoord0 * max(OilReserved.w, 20.0);
        float2 fw    = fwidth(wUV);
        float  wAA   = saturate(1.0 - smoothstep(0.18, 0.55, max(fw.x, fw.y)));
        float2 phase = wUV * (2.0 * PI);
        float  nx    = sin(phase.x) * (0.65 + 0.35 * cos(phase.y));
        float  ny    = sin(phase.y) * (0.65 + 0.35 * cos(phase.x));
        float  wStr  = saturate(OilReserved.z) * wAA * 0.28;
        N = SafeNormalize(N + (T0 * nx + B0 * ny) * wStr, N);
        normalPerturbed = true;
    }

    if (normalPerturbed) {
        T0 = SafeNormalize(T0 - N * dot(T0, N), fallbackT);
        B0 = SafeNormalize(cross(N, T0), float3(0.0, 1.0, 0.0));
    }

    float s, c;
    sincos(OilOptics.z, s, c);
    float3 T_rot = SafeNormalize(T0 * c + B0 * s, T0);
    float3 B_rot = SafeNormalize(B0 * c - T0 * s, B0);

    float3 dNdx = ddx_coarse(N);
    float3 dNdy = ddy_coarse(N);
    float vx = dot(dNdx, T_rot);
    float vy = dot(dNdy, T_rot);
    float ux = dot(dNdx, B_rot);
    float uy = dot(dNdy, B_rot);
    float2 specAAVar = min(max(float2(vx * vx + vy * vy, ux * ux + uy * uy) * 0.25, 0.0) * max(OilFabric.z, 0.0), 0.02);

    // Compute grazing-angle thickened alpha smoothly:
    // - For tangent-space garments (including sheer lace/gradient stockings like TianluStock),
    //   use smooth alpha weighting so low-alpha lace transitions never form hard blotchy islands.
    // - For Model-Space Normal overlays (SlaveTats Body [Ovl0]), keep a gentle sheer floor so ultra-thin tattoos still shine.
    bool   isMSN          = (OilReserved.x >= 0.5);
    float  presence       = isMSN ? smoothstep(0.015, 0.10, diffuse.a) : smoothstep(0.02, 0.28, diffuse.a);
    float  ndv            = saturate(abs(dot(geoN, V)));
    float  edgeStr        = saturate(OilAngleOpacity.x) * saturate(OilOpacityControl.x);
    float  edgePow        = clamp(OilAngleOpacity.y, 0.25, 8.0);
    float  rim            = pow(1.0 - ndv, edgePow);
    float  baseAlpha      = saturate(pow(saturate(diffuse.a), max(OilSurface.w, 0.25)));
    float  thickenedAlpha = saturate(baseAlpha + (1.0 - baseAlpha) * saturate(rim * edgeStr * 0.95 + saturate(OilOpacityControl.y) * 0.35)) * presence;
    float  specAlpha      = isMSN ? max(thickenedAlpha, presence * 0.58) : thickenedAlpha;

    // Sample native Skyrim screen-space shadow mask (t14) safely if bound
    float4 shadowMask = float4(1.0, 1.0, 1.0, 1.0);
    uint smW = 0, smH = 0;
    TexShadowMaskSampler.GetDimensions(smW, smH);
    if (smW > 0 && smH > 0) {
        int2 smCoord = clamp(int2(input.Position.xy), int2(0, 0), int2(int(smW) - 1, int(smH) - 1));
        shadowMask = TexShadowMaskSampler.Load(int3(smCoord, 0));
    }
    float dirShadow = saturate(shadowMask.x);

    // 1. Native Directional Light (sun/moon) with real Skyrim shadow mask
    float3 dirL = SafeNormalize(DirLightDirection, float3(0.0, 0.0, 1.0));
    float3 oilSpec = EvaluateDirectSpecular(N, T_rot, B_rot, specAAVar, V, dirL, DirLightColor * dirShadow, specAlpha);
    float3 sceneDiffuseLight = max(DirLightColor, 0.0.xxx) * (saturate(dot(N, dirL)) * dirShadow);

    // 2. Native Skyrim point lights (up to 7 torches/candles/interior lights) with native point shadows
    int numLights       = min(int(NumLightNumShadowLight.x + 0.5), 7);
    int numShadowLights = min(int(NumLightNumShadowLight.y + 0.5), 4);
    [loop] for (int i = 0; i < numLights; ++i) {
        float3 toLight = PointLightPosition[i].xyz - input.WorldPosition.xyz;
        float radius   = max(PointLightPosition[i].w, 1.0);
        float distSq   = dot(toLight, toLight);
        float atten    = saturate(1.0 - distSq / (radius * radius));
        atten *= atten;
        if (atten > 0.001) {
            float ptShadow = 1.0;
            if (i < numShadowLights) {
                int sel = clamp(int(ShadowLightMaskSelect[i] + 0.5), 0, 3);
                ptShadow = saturate(shadowMask[sel]);
            }
            float3 pL = toLight * rsqrt(max(distSq, 1e-6));
            float3 ptCol = PointLightColor[i].rgb * (atten * ptShadow);
            oilSpec += EvaluateDirectSpecular(N, T_rot, B_rot, specAAVar, V, pL, ptCol, specAlpha);
            sceneDiffuseLight += max(ptCol, 0.0.xxx) * saturate(dot(N, pL));
        }
    }

    // 3. Scene-adaptive ambient silk sheen driven by Skyrim's native DirectionalAmbient
    //    Uses a perceptual lift curve so dim interiors / ENB rooms look glossy & translucent
    //    while pitch-black caves stay dark and bright exteriors never blow out.
    float3 ambientCol = max(mul(DirectionalAmbient, float4(N, 1.0)).rgb, 0.0.xxx);
    float3 upAmb      = max(mul(DirectionalAmbient, float4(0.0, 0.0, 1.0, 1.0)).rgb, 0.0.xxx);
    float  hasSun     = saturate(dot(DirLightColor, float3(0.33, 0.33, 0.33)) * 2.0);
    float  ambShadow  = lerp(1.0, lerp(0.50, 1.0, dirShadow), hasSun);

    float3 baseAmb    = max(ambientCol, upAmb * 0.75);
    float  ambLum     = dot(baseAmb, float3(0.2126, 0.7152, 0.0722));
    float  liftedLum  = pow(saturate(ambLum), 0.55) * smoothstep(0.003, 0.03, ambLum);
    float3 liftedAmb  = (ambLum > 1e-4) ? (baseAmb * (liftedLum / ambLum)) : 0.0.xxx;
    float3 effectiveAmb = max(baseAmb, liftedAmb);
    float3 studioCol  = effectiveAmb * (2.40 * ambShadow * max(OilFinish.w, 0.0));
    // Use real un-lifted ambient (baseAmb) for diffuse/edge tint so ENB shadows never glow milky white
    sceneDiffuseLight += baseAmb * ambShadow;

    float3 camRight = SafeNormalize(cross(float3(0.0, 0.0, 1.0), V), float3(1.0, 0.0, 0.0));
    float3 camUp    = SafeNormalize(cross(V, camRight), float3(0.0, 0.0, 1.0));
    float3 keyL     = SafeNormalize(V * 0.78 + camUp * 0.52 + camRight * 0.34, V);
    float3 rimL     = SafeNormalize(V * 0.35 + camUp * 0.30 - camRight * 0.88, V);

    oilSpec += EvaluateDirectSpecular(N, T_rot, B_rot, specAAVar, V, keyL, studioCol * 0.90, specAlpha);
    oilSpec += EvaluateDirectSpecular(N, T_rot, B_rot, specAAVar, V, rimL, studioCol * 0.50, specAlpha);
    // In bright direct sunlight, dial back broad ambient haze so black stockings stay deep black instead of washing out
    float ambSheenWeight = lerp(0.75, 0.32, hasSun * dirShadow);
    oilSpec += EvaluateAmbientSheen(N, T_rot, B_rot, V, effectiveAmb * ambShadow, specAlpha) * ambSheenWeight;

    // 4. Grazing-angle contour thickening + optional tint-preserving white/color edge + light-stocking soft-knee highlight
    float rimDark       = saturate(rim * edgeStr * (0.78 + 0.35 * saturate(OilOpacityControl.y)));
    float blackDye      = saturate(OilFinish.z) * 0.92;
    float tintPreserve  = saturate(OilReserved.y);
    float diffuseLum    = dot(diffuse.rgb, float3(0.2126, 0.7152, 0.0722));
    float lightFactor   = smoothstep(0.35, 0.85, diffuseLum);

    // Slight base contrast darkening suppresses flat vanilla specular so the sharp oil band pops
    // (softened gently on white/light stockings with tintPreserve enabled so they stay bright and clean)
    float glossContrast = saturate(max(OilOptics.w, 0.0) * lerp(0.14, 0.06, lightFactor * tintPreserve));

    // Allow custom dye (default pure black, or any RGB color!) to strongly dye sheer SlaveTats stockings
    // wherever stocking pixels exist (presence > 0) without touching bare skin (presence == 0)!
    float dyeMask    = lerp(thickenedAlpha, presence, 0.72);
    float dyeAlpha   = blackDye * dyeMask;
    float rimAlpha   = rimDark * thickenedAlpha;
    float blackAlpha = saturate(1.0 - (1.0 - dyeAlpha) * (1.0 - glossContrast * thickenedAlpha));
    float finalDark  = saturate(1.0 - (1.0 - rimAlpha) * (1.0 - blackAlpha));

    // Scene-lit custom dye & tint-preserving edge in LINEAR HDR space (convert sRGB -> linear via pow 2.2)
    // so white/colored stockings and lace patterns match ENB/CS/Vanilla brightness without milky overexposure
    float  detailMod    = lerp(0.82, 1.12, saturate(diffuseLum));
    float3 litScene     = saturate(sceneDiffuseLight);
    float3 linDiffuse   = pow(max(diffuse.rgb, 1e-5.xxx), 2.2);
    float3 linDyeColor  = pow(max(OilDyeColor.rgb, 1e-5.xxx), 2.2);
    float3 dyeAdd       = linDyeColor * (litScene * detailMod * dyeAlpha);

    // When tintPreserve > 0, grazing edges thicken toward the stocking's own (or dyed!) linear scene-lit fiber color
    float3 edgeBaseColor = lerp(linDiffuse, linDyeColor, saturate(OilFinish.z));
    float3 litEdgeColor  = edgeBaseColor * litScene;
    float3 edgeTintAdd   = litEdgeColor * (rimAlpha * tintPreserve);

    // Soft-knee HDR specular compression: prevents bright sunlight (e.g. Cabbage CS) from washing out black stockings
    // and prevents blown-out flat highlights on white stockings
    float  knee     = lerp(0.24, 0.48, lightFactor);
    float3 softSpec = oilSpec / (1.0 + oilSpec * knee);
    float  specMask = isMSN ? presence : saturate(baseAlpha * 1.35) * presence;
    float3 finalAdd = (softSpec * specMask) + edgeTintAdd + dyeAdd;

    return float4(finalAdd, finalDark);
}
