/* What choose.comp and mix.comp both go by, when they ask how well a motion fits. */
const float GAP = 0.1;      /* what counts against one that only one of the frames shows, and once more when none does */
const float MOST = 0.55;    /* and the most that can count against it, beside that the frames differ */
/* How much of what moves so each of the frames shows: xy. Of what they show of it, how much it counts that they differ (x);
 * and what counts against it anyway (y). */
vec2 weigh(vec2 w) { float both = w.x * w.y, most = max(w.x, w.y); return vec2(1.0 - most + both * most, (1.0 - both) * (2.0 - most) * GAP); }
/* How much the overlay leaves open of a place, by the search's second level (a). It is a little wider there than the
 * overlay itself, which is as it should be: round a letter there is its edge and its shadow. */
vec2 left_open(vec2 a) { return clamp(5.0 * a - 2.0, 0.0, 1.0); }
