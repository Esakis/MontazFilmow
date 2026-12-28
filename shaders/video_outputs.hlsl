#include "video.hlsl"

// Oba cele dostają te same wartości RGBA. D3D11 zapisuje kanały
// w kolejności wynikającej z formatu każdego celu.
void videoOutputs(float4 position : SV_Position,
                  out float4 bgra : SV_Target0, out float4 rgba : SV_Target1)
{
    float4 color = videoPixel(position);
    bgra = color;
    rgba = color;
}
