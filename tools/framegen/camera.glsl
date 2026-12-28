/* The motion of the game's camera between two frames, as camera.comp finds it. A place (x, y) of the frame before, from
 * its middle and in halves of its width, that is as near as n goes to (a.p / c.p, b.p / c.p), p being (x, y, 1, n); and
 * back the same way. Whatever stands still in the game's world does, at any distance and with any lens. */
layout(std430, binding = 12) buffer camera
{
    vec4 its[6];        /* a, b, c; and those of the way back */
    float sure;         /* 1 when it is known */
    float unit;         /* how near things are on the whole, which n is counted in; 0 when the last search came to nothing */
    uint fit; uint all; /* patches that go as it says, of so many looked at, those that keep their places a twentieth each */
    float moves;        /* how much of what was looked at goes anywhere: there is nothing to tell a camera by without */
};
/* How a place goes, in pixels, and how many times as far away it is then. */
vec3 camera_moves(vec2 p, vec2 frame, float n, int way)
{
    vec4 q = vec4((2.0 * p - frame) / frame.x, 1.0, n * unit); float d = dot(its[way + 2], q);
    return vec3(0.5 * (vec2(dot(its[way], q), dot(its[way + 1], q)) / d * frame.x + frame) - p, d);
}
