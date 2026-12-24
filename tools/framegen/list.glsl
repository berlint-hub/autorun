/* The patches of a level that are not done yet: slope.comp says which, chess.comp works on them. Those of either colour of the chessboard are
 * by themselves, x and y in half a word each. */
#include "counts.glsl"
layout(std430, binding = 11) buffer list { uint work[]; };
