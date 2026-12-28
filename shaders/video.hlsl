Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
SamplerState videoSampler : register(s0);

cbuffer VideoParameters : register(b0)
{
    float4 levels;     // Y offset, Y scale, UV offset, UV scale
    float4 coefficients; // Rv, Gu, Gv, Bu
    float4 geometry;   // center and scaled size
    float4 rotation;   // cosine, sine
    float4 dimensions; // visible NV12 size and actual texture size
    float4 bounds;     // image bounding rectangle in canvas pixels
};

float4 videoVertex(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}

float4 videoPixel(float4 position : SV_Position) : SV_Target
{
    if (any(position.xy < bounds.xy) || any(position.xy >= bounds.zw))
        return float4(0, 0, 0, 1);

    float2 delta = position.xy - geometry.xy;
    float2 source = float2(dot(delta, float2(rotation.x, rotation.y)),
                           dot(delta, float2(-rotation.y, rotation.x))) / geometry.zw + 0.5;
    if (any(source < 0) || any(source >= 1))
        return float4(0, 0, 0, 1);

    // Poza widocznym obrazem dekoder może zostawić dopełnienie tekstury.
    float2 pixel = source * dimensions.xy;
    float2 yPos = clamp(pixel, 0.5, dimensions.xy - 0.5) / dimensions.zw;
    float2 uvPos = clamp(pixel, 1.0, ceil(dimensions.xy * 0.5) * 2.0 - 1.0) / dimensions.zw;
    float y = (luma.SampleLevel(videoSampler, yPos, 0) - levels.x) * levels.y;
    float2 uv = (chroma.SampleLevel(videoSampler, uvPos, 0) - levels.z) * levels.w;
    return float4(saturate(y + float3(coefficients.x * uv.y,
        dot(coefficients.yz, uv), coefficients.w * uv.x)), 1);
}
