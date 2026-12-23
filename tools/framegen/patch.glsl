/* A patch of 8x8 texels round the middle of a cell of 4x4, looked at in seven spots, each of them three places
 * (feature1.comp): how well a motion fits it, and the step that betters it. The motion is that of the patch's middle; grow
 * says how it changes across (what is ahead comes nearer and grows): xy per pixel to the right, zw per pixel down. The
 * misfit is relative to the patch's own contrast: 0 it fits, about 1 it has nothing to do with it. All lengths are in
 * pixels of the frame.
 * A read takes the GPU a thousand clocks, in which it can take others: so whatever can be read is asked for as soon as its
 * place is known, and used after. But what is on its way holds registers, and the more of them a thread has, the fewer
 * threads the GPU runs at a time: so of many motions AHEAD spots are on their way, and one more for each that is used. */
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
motion best; fit found; float least = 1e9;                  /* the best so far, how it fits, and that with what else counts */
/* What a pass has to say: which motions there are to try, what one of them costs besides its misfit, and what it has to work
 * out for that, while the first reads are on their way. */
motion candidate(int i);
float cost(int i);
void meanwhile();

vec2 carry(motion m, vec2 o) { return m.v + m.grow.xy * o.x + m.grow.zw * o.y; }
/* asks for the patch itself, */
void ask(ivec2 at)
{
    vec2 p = vec2(at) * 4.0 + 2.0; mid = p * scale;
    UNROLL for (int k = 0; k < SPOTS; k++) mine[k] = textureLod(here, (p + SPOT[k]) * one, 0.0);
}
/* and works out what the motions are measured with */
void load()
{
    float n = 0.0, s = 0.0, ss = 0.0; vec2 sum = vec2(0.0); vec3 h = vec3(0.0);
    UNROLL for (int k = 0; k < SPOTS; k++)
    {
        vec4 a = mine[k]; a.rgb /= max(a.a, 1e-3); mine[k] = a;
        n += a.a; s += a.a * (a.r + a.g + a.b); ss += a.a * dot(a.rgb, a.rgb); sum += a.a * (a.gb - a.r);
    }
    float i = 1.0 / max(n, 1e-3); mean = sum * i; s *= i / 3.0;
    contrast = 1.0 / (max(ss * i / 3.0 - s * s, 0.0) + NOISE * NOISE); enough = max(0.1875 * float(SPOTS), 0.35 * n);
    /* Gauss and Newton: the inverse of the slopes' square, which does not change with the motion tried */
    UNROLL for (int k = 0; k < SPOTS; k++) { vec2 g = mine[k].gb - mine[k].r - mean; h += mine[k].a * g.xxy * g.xyy; }
    h = h * i + vec3(HOLD, 0.0, HOLD); inverse_ = h * (-scale / (h.x * h.z - h.y * h.y));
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
/* Tries so many motions, from the first on. */
void try_(int first, int count)
{
    vec4 its[AHEAD]; sums all_ = NONE;
    UNROLL for (int i = 0; i < AHEAD; i++) its[i] = look(candidate(first + i / SPOTS), i % SPOTS);
    if (first == 0) { load(); meanwhile(); }
    UNROLL for (int i = 0; i < count * SPOTS; i++)
    {
        int next = i + AHEAD; add(all_, i % SPOTS, its[i % AHEAD]);
        if (next < count * SPOTS) its[i % AHEAD] = look(candidate(first + next / SPOTS), next % SPOTS);
        if (i % SPOTS < SPOTS - 1) continue;
        /* a motion takes the place of the best so far if it fits better */
        int k = first + i / SPOTS; motion m = candidate(k); fit f = measure(all_); float e = f.e + cost(k); bool c = e < least; all_ = NONE;
        least = min(least, e); best.v = mix(best.v, m.v, bvec2(c)); best.grow = mix(best.grow, m.grow, bvec4(c));
        found.e = mix(found.e, f.e, c); found.n = mix(found.n, f.n, c); found.to = mix(found.to, f.to, bvec2(c));
    }
}
/* A step from the best motion, if it helps. */
void better()
{
    vec2 s = found.to; motion m = best; m.v += s * min(1.0, REACH * scale * inversesqrt(dot(s, s) + 1e-6)); vec4 its[SPOTS]; sums all_ = NONE;
    UNROLL for (int k = 0; k < SPOTS; k++) its[k] = look(m, k);
    UNROLL for (int k = 0; k < SPOTS; k++) add(all_, k, its[k]);
    fit f = measure(all_); bool b = f.e < found.e;
    best.v = mix(best.v, m.v, bvec2(b)); found.e = min(found.e, f.e); found.n = mix(found.n, f.n, b);
}
