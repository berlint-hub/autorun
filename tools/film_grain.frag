/* Film grain, the scanlines and the screen's edges over a finished picture, for win32u's
 * dlls/win32u/vulkan.c: read from a copy of it, as it is stored. */
#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_samplerless_texture_functions : require

layout(binding = 0) uniform texture2D picture;
layout(push_constant) uniform pushConstants { vec4 lines, grain, edge; };
layout(location = 0) out vec4 color;
#include "scanlines.glsl"

void main()
{
    ivec2 at = ivec2( gl_FragCoord.xy );
    vec3 c = min( finish( texelFetch( picture, at, 0 ).rgb, lines, grain, edge, at ), 1.0 );

    /* an image of sRGB is written as light */
    if (grain.w > 0.0) c = mix( pow( (c + 0.055) / 1.055, vec3( 2.4 ) ), c / 12.92, lessThanEqual( c, vec3( 0.04045 ) ) );
    color = vec4( c, 1.0 );
}
