Texture2D<float4> image : register(t0);
Texture2D<float4> captions : register(t1);
SamplerState imageSampler : register(s0);

cbuffer CompositeParameters : register(b0)
{
    float4 geometry; // środek i rozmiar przed obrotem
    float4 bounds;   // lewa, górna, prawa i dolna granica obwiedni
    float4 rotation; // cos, sin, obecność obrazu i napisów
    float4 effects;
    float4 lumaWeights;
    float4 correction;
};

float4 compositeVertex(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}

void compositePixel(float4 position : SV_Position,
                    out float4 bgra : SV_Target0, out float4 rgba : SV_Target1)
{
    float3 rgb = 0;
    if (rotation.z != 0 && all(position.xy >= bounds.xy) && all(position.xy < bounds.zw))
    {
        float2 delta = position.xy - geometry.xy;
        float2 uv = float2(dot(delta, float2(rotation.x, rotation.y)),
                           dot(delta, float2(-rotation.y, rotation.x))) / geometry.zw + 0.5;
        if (all(uv >= 0) && all(uv < 1))
            rgb = applyColor(image.SampleLevel(imageSampler, uv, 0).rgb, effects, lumaWeights.xyz,
                             correction);
    }

    if (rotation.w != 0)
    {
        float4 ink = captions.Load(int3(int2(position.xy), 0));
        rgb = ink.rgb + rgb * (1 - ink.a);
    }

    bgra = float4(rgb, 1);
    rgba = bgra;
}
