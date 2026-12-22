/* A patch of 16 texels, every other one of 8x8, round the middle of a cell of 4x4: how well a motion fits it, and the
 * step that betters it. The motion is that of the patch's middle; grow says how it changes across (what is ahead comes
 * nearer and grows): xy per pixel to the right, zw per pixel down. The misfit is relative to the patch's own contrast:
 * 0 it fits, about 1 it has nothing to do with it. All lengths are in pixels of the frame. */
const float UNKNOWN = 0.6, NOISE = 0.006, HOLD = 1e-5, REACH = 2.0, WORST = 1.5;
const vec2 TAP[16] = vec2[](vec2(0, 0), vec2(2, 1), vec2(4, 0), vec2(6, 1), vec2(1, 2), vec2(3, 3), vec2(5, 2), vec2(7, 3),
                            vec2(0, 4), vec2(2, 5), vec2(4, 4), vec2(6, 5), vec2(1, 6), vec2(3, 7), vec2(5, 6), vec2(7, 7));
vec4 mine[16];  /* brightness, its slope, how much is overlay */
float whole;    /* how much of the patch is not */
vec2 mid;       /* the patch's middle */
vec2 to_uv;     /* from pixels to the level's texture */
struct fit { float e; vec2 step_; float n; };
vec2 carry(vec2 v, vec4 grow, vec2 o) { return v + grow.xy * o.x + grow.zw * o.y; }
bool within(vec2 p, vec2 half_) { return all(lessThanEqual(abs(p - half_), half_)); }
void load(ivec2 at)
{
    ivec2 corner = at * 4 - 2, last_ = ivec2(size) - 1;
    mid = (vec2(at) * 4.0 + 2.0) * scale; to_uv = 1.0 / (size * scale); whole = 0.0;
    for (int i = 0; i < 16; i++)
    {
        vec4 a = texelFetch(here, clamp(corner + ivec2(TAP[i]), ivec2(0), last_), 0);
        mine[i] = mix(vec4(0.0, 0.0, 0.0, 1.0), a, bvec4(within(mid + (TAP[i] - 3.5) * scale, 0.5 * frame)));
        whole += 1.0 - mine[i].a;
    }
}
fit measure(vec2 v, vec4 grow)
{
    float n = 0.0, sd = 0.0, ss = 0.0, st = 0.0, tt = 0.0; vec2 sg = vec2(0.0), b = vec2(0.0); vec3 xx = vec3(0.0);
    /* where the samples are in the other frame, in its texture's units */
    vec2 half_ = 0.5 * frame * to_uv, right = (vec2(1.0, 0.0) + grow.xy) * (scale * to_uv), down = (vec2(0.0, 1.0) + grow.zw) * (scale * to_uv);
    vec2 first = (mid + v) * to_uv - 3.5 * (right + down);
    for (int i = 0; i < 16; i++)
    {
        vec2 p = first + right * TAP[i].x + down * TAP[i].y, r = textureLod(there, p, 0.0).ra; vec4 a = mine[i];
        float d = r.x - a.r, w = mix(0.0, (1.0 - a.a) * (1.0 - r.y), within(p, half_));
        vec4 k = w * vec4(d, a.rgb);
        n += w; sd += k.x; ss += k.x * d; st += k.y; tt += k.y * a.r; sg += k.zw; b += k.x * a.yz; xx += k.zzw * a.yzz;
    }
    fit f; f.n = n / 16.0; f.e = UNKNOWN; f.step_ = vec2(0.0);
    if (n < max(3.0, 0.35 * whole)) return f;    /* too little of it is seen in both frames */
    float i = 1.0 / n, contrast = max(tt * i - st * st * i * i, 0.0) + NOISE * NOISE;
    sd *= i; sg *= i;
    f.e = sqrt(max(ss * i - sd * sd, 0.0) / contrast);
    b = b * i - sg * sd; xx = xx * i - sg.xxy * sg.xyy + vec3(HOLD, 0.0, HOLD);
    float det = xx.x * xx.z - xx.y * xx.y;
    if (det > 1e-14) f.step_ = -vec2(xx.z * b.x - xx.y * b.y, xx.x * b.y - xx.y * b.x) / det;
    return f;
}
/* Two Gauss-Newton steps, as long as they help. */
void better(inout vec2 v, vec4 grow, inout fit f)
{
    for (int i = 0; i < 2; i++)
    {
        vec2 d = f.step_; float l = length(d);
        if (l > REACH) d *= REACH / l;
        if (l < 0.01) break;
        fit g = measure(v + d * scale, grow);
        if (g.e >= f.e) break;
        v += d * scale; f = g;
    }
}
