/* A patch of 16 texels, every other one of 8x8, round the middle of a cell of 4x4: how well a motion fits it, and the
 * step that betters it. The motion is that of the patch's middle; grow says how it changes across (what is ahead comes
 * nearer and grows): xy per pixel to the right, zw per pixel down. The misfit is relative to the patch's own contrast:
 * 0 it fits, about 1 it has nothing to do with it. All lengths are in pixels of the frame. */
const float UNKNOWN = 0.6, NOISE = 0.006, HOLD = 1e-5, REACH = 2.0, WORST = 1.5;
#define EACH(F) F(0, 0, 0) F(1, 2, 1) F(2, 4, 0) F(3, 6, 1) F(4, 1, 2) F(5, 3, 3) F(6, 5, 2) F(7, 7, 3) \
                F(8, 0, 4) F(9, 2, 5) F(10, 4, 4) F(11, 6, 5) F(12, 1, 6) F(13, 3, 7) F(14, 5, 6) F(15, 7, 7)
vec4 mine[16];  /* brightness, its slope, how much is overlay */
vec2 mid;       /* the patch's middle */
vec2 to_uv;     /* from pixels to the level's texture */
struct fit { float e; vec2 step_; float n; };
vec2 carry(vec2 v, vec4 grow, vec2 o) { return v + grow.xy * o.x + grow.zw * o.y; }
bool within(vec2 p) { return all(greaterThanEqual(p, vec2(0.0))) && all(lessThanEqual(p, frame)); }
void load(ivec2 at)
{
    ivec2 corner = at * 4 - 2;
    mid = (vec2(at) * 4.0 + 2.0) * scale; to_uv = 1.0 / (size * scale);
#define F(I, X, Y) mine[I] = within(mid + (vec2(X, Y) - 3.5) * scale) ? texelFetch(here, corner + ivec2(X, Y), 0) : vec4(0.0, 0.0, 0.0, 1.0);
    EACH(F)
#undef F
}
fit measure(vec2 v, vec4 grow)
{
    float n = 0.0, sd = 0.0, ss = 0.0, st = 0.0, tt = 0.0, all_ = 0.0; vec2 sg = vec2(0.0), b = vec2(0.0); vec3 xx = vec3(0.0);
#define F(I, X, Y) { vec4 a = mine[I]; vec2 o = (vec2(X, Y) - 3.5) * scale, p = mid + o + carry(v, grow, o), r = textureLod(there, p * to_uv, 0.0).ra; \
    float d = r.x - a.r, w = 1.0 - a.a; all_ += w; w = within(p) ? w * (1.0 - r.y) : 0.0; float wd = w * d; vec2 wg = w * a.yz; \
    n += w; sd += wd; ss += wd * d; st += w * a.r; tt += w * a.r * a.r; sg += wg; b += wd * a.yz; xx += vec3(wg.x * a.y, wg.x * a.z, wg.y * a.z); }
    EACH(F)
#undef F
    fit f; f.n = n / 16.0; f.e = UNKNOWN; f.step_ = vec2(0.0);
    if (n < max(3.0, 0.35 * all_)) return f;    /* too little of it is seen in both frames */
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
