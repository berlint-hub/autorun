/* What is counted of a pair of frames: judge.comp's four, for the processor; how much further things go than in the pair
 * before, counted by judge.comp, put together by pace.comp and used by dense.comp; and the patches that wait for
 * chess.comp. All of it is 0 but for pace when the work for the pair begins. */
#ifndef RATIOS
#define RATIOS uint ratios[64]
#endif
layout(std430, binding = 10) buffer counts
{
    uint known; uint bad; uint pairs; uint rough;
    float further;      /* log2 of how many times as far most of the picture goes, */
    float apart;        /* and how much the parts of it differ there; */
    uint told;          /* 0 while that is not known */
    float pace;         /* the time between the two frames, in those between the two before: the processor's word, or this */
    RATIOS;             /* 16 for each doubling, from a quarter up to four times */
    uint waiting[20];   /* so many patches of either colour, for each direction of each level */
    vec2 whole;         /* how far the picture goes as a whole, in pixels (whole.comp) */
};
