/* A patch of 8x8 texels round the middle of a cell of 4x4, looked at in seven spots, each of them three places
 * (feature1.comp): how well a motion fits it, and the step that betters it. The motion is that of the patch's middle; grow
 * says how it changes across (what is ahead comes nearer and grows): xy per pixel to the right, zw per pixel down. The
 * misfit is relative to the patch's own contrast: 0 it fits, about 1 it has nothing to do with it. All lengths are in
 * pixels of the frame.
 * A read takes the GPU a thousand clocks, in which it can take others: so whatever can be read is asked for as soon as its
 * place is known, and used after. */
const float UNKNOWN = 0.6, NOISE = 0.006, HOLD = 1e-5, REACH = 2.0, WORST = 1.5;
const int SPOTS = 7;
/* a spot's first place from the patch's middle, in texels */
const vec2 SPOT[SPOTS] = vec2[](vec2(-3.5, -2.5), vec2(-0.5, -3.5), vec2(2.5, -1.5), vec2(-3.5, 0.5), vec2(-0.5, 2.5), vec2(2.5, 1.5), vec2(-0.5, -0.5));
vec4 mine[SPOTS];           /* the brightness there, and how much of it is seen: not overlay, nor outside */
vec2 mean; vec3 inverse_;   /* the slopes' mean, and the inverse of their square: from differences to a step */
float contrast, enough;     /* one over the contrast squared; how much has to be seen in both frames */
vec2 mid;                   /* the patch's middle */
struct motion { vec2 v; vec4 grow; };
struct sums { float n; float d; float dd; vec3 by; };       /* what a motion's spots add up to, */
const sums NONE = sums(0.0, 0.0, 0.0, vec3(0.0));
struct fit { float e; float n; vec2 to; };                  /* and what comes of it: the misfit, how much is seen, the step */
vec2 carry(motion m, vec2 o) { return m.v + m.grow.xy * o.x + m.grow.zw * o.y; }
/* asks for the patch itself, */
void ask(vec2 at)
{
    vec2 p = at * 4.0 + 2.0; mid = p * scale;
    UNROLL for (int k = 0; k < SPOTS; k++) mine[k] = textureLod(here, (p + SPOT[k]) * one, 0.0);
}
/* and works out what the motions are measured with; what was read is the brightness times how much of it is seen */
void load()
{
    float n = 0.0, s = 0.0, ss = 0.0; vec2 sum = vec2(0.0); vec3 h = vec3(0.0);
    UNROLL for (int k = 0; k < SPOTS; k++)
    {
        vec4 a = mine[k]; vec3 b = a.rgb / max(a.a, 1e-3); vec2 g = b.gb - b.r, ag = a.gb - a.r; mine[k].rgb = b;
        n += a.a; s += a.r + a.g + a.b; ss += dot(a.rgb, b); sum += ag; h += ag.xxy * g.xyy;
    }
    float i = 1.0 / max(n, 1e-3); mean = sum * i; s *= i / 3.0;
    contrast = 1.0 / (max(ss * i / 3.0 - s * s, 0.0) + NOISE * NOISE); enough = max(0.1875 * float(SPOTS), 0.35 * n);
    /* Gauss and Newton: the inverse of the slopes' square, which does not change with the motion tried */
    h = h * i - mean.xxy * mean.xyy + vec3(HOLD, 0.0, HOLD); inverse_ = h * (-scale / (h.x * h.z - h.y * h.y));
}
/* the other frame, where a motion takes a spot of the patch; what that adds; and how well the motion fits, after all spots */
vec4 look(motion m, int k)
{
    vec2 right = vec2(1.0 + m.grow.x, m.grow.y) * one, down = vec2(m.grow.z, 1.0 + m.grow.w) * one;
    return textureLod(there, (mid + m.v) * to_uv + right * SPOT[k].x + down * SPOT[k].y, 0.0);
}
void add(inout sums s, int k, vec4 its)
{
    vec3 d = its.rgb - mine[k].rgb * its.a; float w = mine[k].a * its.a, x = w * (d.r + d.g + d.b);
    s.n += w * its.a; s.d += x; s.dd += mine[k].a * dot(d, d); s.by += x * mine[k].rgb;
}
fit measure(sums s)
{
    float i = 1.0 / max(3.0 * s.n, 1e-3), d = s.d * i; vec2 g = (s.by.gb - s.by.r - s.d * mean) * i; fit f;
    f.n = s.n; f.to = vec2(inverse_.z * g.x - inverse_.y * g.y, inverse_.x * g.y - inverse_.y * g.x);
    f.e = mix(min(sqrt(max(s.dd * i - d * d, 0.0) * contrast), WORST), UNKNOWN, s.n < enough);
    return f;
}
/* all of it for one motion; and the motion a step further, but not too far */
fit try_(motion m)
{
    vec4 its[SPOTS]; sums all_ = NONE;
    UNROLL for (int k = 0; k < SPOTS; k++) its[k] = look(m, k);
    UNROLL for (int k = 0; k < SPOTS; k++) add(all_, k, its[k]);
    return measure(all_);
}
vec2 step_(vec2 v, vec2 to) { return v + to * min(1.0, REACH * scale * inversesqrt(dot(to, to) + 1e-6)); }
