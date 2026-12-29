/* What the Scanlines setting makes of the screen's line y: struct scanlines
 * (horizon-wine/source/scanlines.h), all 0 while it is off. For a shader that
 * writes the screen's image anyway: as a pass of their own the lines are read
 * and written all over again. */
float scanline(vec4 lines, int y)
{
    if (lines.x < 1.0) return 1.0;
    return mix(lines.y, lines.z, min((0.5 - 0.5 * cos(6.28318530718 * mod(float(y), lines.x) / lines.x)) / lines.w, 1.0));
}

/* The Film grain setting (struct scanlines' other half): c, 0 to 1 as it is
 * stored, with the noise of its pixel in this picture. */
vec3 film_grain(vec3 c, vec4 grain, ivec2 at)
{
    if (grain.x <= 0.0) return c;
    /* PCG's hash; the difference of its halves is mostly small, as grain is */
    uint n = (uint(at.x) + (uint(at.y) << 12u) + (uint(grain.z) << 22u)) * 747796405u + 2891336453u;
    n = ((n >> ((n >> 28u) + 4u)) ^ n) * 277803737u; n ^= n >> 22u;
    float l = dot(c, vec3(0.299, 0.587, 0.114)), off = (float(n >> 16u) - float(n & 0xffffu)) / 65535.0;
    return clamp(c + off * (grain.x * 4.0 * l * (1.0 - l) + grain.y * clamp(32.0 * min(l, 1.0 - l), 0.0, 1.0)), 0.0, 1.0);
}

/* Both, in their order. */
vec3 finish(vec3 c, vec4 lines, vec4 grain, ivec2 at)
{
    return film_grain(c, grain, at) * scanline(lines, at.y);
}
