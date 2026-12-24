# AMD FidelityFX Super Resolution 1

`ffx_a.h` and `ffx_fsr1.h` are unmodified from
https://github.com/GPUOpen-Effects/FidelityFX-FSR (v1.20210629, MIT, see
`LICENSE.txt`). Nothing is compiled from them any more:
`tools/fshack_easu.comp` and `tools/fshack_rcas.comp`, the two passes of the
Upscaling setting's FSR 1.0 mode, are their arithmetic (`FsrEasuF` and
`FsrRcasF`) written anew, in some 450 instructions of the console's GPU
instead of 712. The headers are here to be read beside them, and for their
license. `tools/make_fshack_shaders.py` compiles both passes into
`dlls/win32u/fshack_fsr_spv.h`, and `horizon-wine/tests/fsr_reference.h` has
the headers' arithmetic in doubles, which the passes are held to.
