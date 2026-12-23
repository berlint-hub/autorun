/* What is counted of a pair of frames: judge.comp's four, for the processor; and how much further things go than in the
 * pair before, counted by judge.comp, put together by pace.comp and used by dense.comp. */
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
};
