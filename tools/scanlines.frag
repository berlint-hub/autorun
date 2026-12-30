/* The scanlines and the screen's edges over a finished picture, for win32u's
 * dlls/win32u/vulkan.c: blended as 2 * this * the picture (DST_COLOR, SRC_COLOR),
 * so that a line can get brighter too. Nothing has to be read or copied for it. */
#version 450
#extension GL_GOOGLE_include_directive : require

layout(push_constant) uniform pushConstants { vec4 lines, grain, edge; };
layout(location = 0) out vec4 color;
#include "scanlines.glsl"

void main()
{
    float at_edge = screen_edge( edge, gl_FragCoord.xy );

    /* An image of sRGB is blended as light: near enough to 2.2, as scanlines_for has it for the lines. */
    if (grain.w > 0.0) at_edge *= at_edge;
    color = vec4( vec3( 0.5 * at_edge * scanline( lines, int( gl_FragCoord.y ) ) ), 1.0 );
}
