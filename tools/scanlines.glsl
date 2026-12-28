/* What the Scanlines setting makes of the screen's line y: struct scanlines
 * (horizon-wine/source/scanlines.h), all 0 while it is off. For a shader that
 * writes the screen's image anyway: as a pass of their own the lines are read
 * and written all over again. */
float scanline(vec4 lines, int y)
{
    if (lines.x < 1.0) return 1.0;
    return mix(lines.y, lines.z, min((0.5 - 0.5 * cos(6.28318530718 * mod(float(y), lines.x) / lines.x)) / lines.w, 1.0));
}
