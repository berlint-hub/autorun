/* A patch of 8x8 texels round the middle of a cell of 4x4, looked at in seven spots, each of them three places
 * (feature1.comp): how well a motion fits it, and the step that betters it. The motion is that of the patch's middle; grow
 * says how it changes across (what is ahead comes nearer and grows): xy per pixel to the right, zw per pixel down. The
 * misfit is relative to the patch's own contrast: 0 it fits, about 1 it has nothing to do with it. All lengths are in
 * pixels of the frame.
 * A read takes the GPU hundreds of clocks, in which it can take others: so everything that can be read at once is asked
 * for first, and used after. */
const float UNKNOWN = 0.6, NOISE = 0.006, HOLD = 1e-5, REACH = 2.0, WORST = 1.5;
const int SPOTS = 7;
/* a spot's first place from the patch's middle, in texels */
const vec2 SPOT[SPOTS] = vec2[](vec2(-3.5, -2.5), vec2(-0.5, -3.5), vec2(2.5, -1.5), vec2(-3.5, 0.5), vec2(-0.5, 2.5), vec2(2.5, 1.5), vec2(-0.5, -0.5));
vec4 mine[SPOTS];           /* the brightness there, and how much of it is seen: not overlay, nor outside */
vec2 pull[SPOTS];           /* where a difference there pulls the motion */
float contrast, enough;     /* one over the contrast squared; how much has to be seen in both frames */
vec2 mid, to_uv, one;       /* the patch's middle; from pixels, and from texels, to the level's texture */
struct fit { float e; float n; vec2 to; };      /* the misfit, how much is seen, the step */
fit found;                  /* the best so far, */
vec2 best; vec4 best_grow;  /* and the motion it is of */
vec2 carry(vec2 v, vec4 grow, vec2 o) { return v + grow.xy * o.x + grow.zw * o.y; }
void load(ivec2 at)
{
    vec2 p = vec2(at) * 4.0 + 2.0, mean = vec2(0.0); float n = 0.0, s = 0.0, ss = 0.0; vec3 h = vec3(0.0);
    one = 1.0 / size; to_uv = one / scale; mid = p * scale;
    for (int k = 0; k < SPOTS; k++) mine[k] = textureLod(here, (p + SPOT[k]) * one, 0.0);
    for (int k = 0; k < SPOTS; k++)
    {
        vec4 a = mine[k]; a.rgb /= max(a.a, 1e-3); vec2 slope = a.gb - a.r;
        mine[k] = a; pull[k] = slope; n += a.a; s += a.a * (a.r + a.g + a.b); ss += a.a * dot(a.rgb, a.rgb); mean += a.a * slope;
    }
    float i = 1.0 / max(n, 1e-3); mean *= i; s *= i / 3.0;
    contrast = 1.0 / (max(ss * i / 3.0 - s * s, 0.0) + NOISE * NOISE); enough = max(0.1875 * float(SPOTS), 0.35 * n);
    /* Gauss and Newton: the inverse of the slopes' square, which does not change with the motion tried */
    for (int k = 0; k < SPOTS; k++) { vec2 g = pull[k] - mean; pull[k] = g; h += mine[k].a * g.xxy * g.xyy; }
    h = h * i + vec3(HOLD, 0.0, HOLD); h *= -scale / (h.x * h.z - h.y * h.y);
    for (int k = 0; k < SPOTS; k++) { vec2 g = pull[k]; pull[k] = vec2(h.z * g.x - h.y * g.y, h.x * g.y - h.y * g.x); }
}
fit measure(vec2 v, vec4 grow)
{
    vec2 first = (mid + v) * to_uv, right = vec2(1.0 + grow.x, grow.y) * one, down = vec2(grow.z, 1.0 + grow.w) * one, to = vec2(0.0);
    float n = 0.0, sd = 0.0, ss = 0.0; vec4 its[SPOTS]; fit f;
    for (int k = 0; k < SPOTS; k++) its[k] = textureLod(there, first + right * SPOT[k].x + down * SPOT[k].y, 0.0);
    for (int k = 0; k < SPOTS; k++)
    {
        vec3 d = its[k].rgb - mine[k].rgb * its[k].a; float w = mine[k].a * its[k].a, x = w * (d.r + d.g + d.b);
        n += w * its[k].a; sd += x; ss += mine[k].a * dot(d, d); to += x * pull[k];
    }
    float i = 1.0 / max(3.0 * n, 1e-3); sd *= i;
    f.n = n; f.to = to * i; f.e = mix(min(sqrt(max(ss * i - sd * sd, 0.0) * contrast), WORST), UNKNOWN, n < enough);
    return f;
}
/* A step from the best motion, if it helps. */
void better()
{
    vec2 s = found.to, v = best + s * min(1.0, REACH * scale * inversesqrt(dot(s, s) + 1e-6)); fit f = measure(v, best_grow); bool b = f.e < found.e;
    best = mix(best, v, bvec2(b)); found.e = min(found.e, f.e); found.n = mix(found.n, f.n, b);
}
