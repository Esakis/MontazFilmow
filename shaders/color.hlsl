float srgbToLinear(float channel)
{
    channel = saturate(channel);
    return channel <= 0.04045 ? channel / 12.92 : pow((channel + 0.055) / 1.055, 2.4);
}

float linearToSrgb(float channel)
{
    channel = saturate(channel);
    return channel <= 0.0031308 ? 12.92 * channel : 1.055 * pow(channel, 1.0 / 2.4) - 0.055;
}

float3 applyColor(float3 rgb, float4 effects, float3 lumaWeights, float4 correction)
{
    // Same order as ColorFilter::apply. RGB gains are 2^(EV + T/2), 2^EV,
    // 2^(EV - T/2). Saturation scales the distance from linear luminance.
    // A negative saturation is the sentinel for bypass or neutral correction.
    if (correction.w >= 0)
    {
        float3 linearRgb = correction.xyz * float3(srgbToLinear(rgb.r), srgbToLinear(rgb.g),
                                                   srgbToLinear(rgb.b));
        float y = dot(linearRgb, lumaWeights);
        linearRgb = y + correction.w * (linearRgb - y);
        rgb = float3(linearToSrgb(linearRgb.r), linearToSrgb(linearRgb.g), linearToSrgb(linearRgb.b));
    }

    // The legacy filters use encoded RGB, before captions are composited.
    if (effects.w == 0)
        return rgb;

    float grey = dot(rgb, lumaWeights);
    rgb = lerp(rgb, grey.xxx, effects.x);
    return saturate((rgb - 0.5) * effects.y + 0.5 + effects.z);
}
