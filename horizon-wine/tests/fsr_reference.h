/* FSR 1 on the CPU, after its own header (tools/fsr1/ffx_fsr1.h, FsrEasuF and
 * FsrRcasF): what the passes of gl_postfx.h (tests/gl_postfx.c) and of
 * tools/fshack_*.comp (tests/fshack_fsr.c) have to come to, wherever the
 * picture goes. */
#ifndef FSR_REFERENCE_H
#define FSR_REFERENCE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Red, green and blue from 0 to 1, a row after another. */
struct cpu_picture { int width, height; double (*at)[3]; };

/* The header's quick reciprocals (ffx_a.h), which the shaders made of it have;
 * the others divide. */
static int cpu_quick;

static double from_bits( uint32_t bits ) { float v; memcpy( &v, &bits, sizeof(v) ); return v; }
static uint32_t to_bits( float v ) { uint32_t bits; memcpy( &bits, &v, sizeof(v) ); return bits; }
static double reciprocal( double v ) { return cpu_quick ? from_bits( 0x7ef07ebb - to_bits( v ) ) : 1 / v; }
static double reciprocal_root( double v ) { return cpu_quick ? from_bits( 0x5f347d74 - (to_bits( v ) >> 1) ) : 1 / sqrt( v ); }
static double finer_reciprocal( double v )
{
    const double about = from_bits( 0x7ef19fff - to_bits( v ) );
    return cpu_quick ? about * (2 - about * v) : 1 / v;
}

static double clamped( double v, double low, double high ) { return v < low ? low : v > high ? high : v; }

static const double *texel( const struct cpu_picture *p, int x, int y )
{
    return p->at[(int)clamped( y, 0, p->height - 1 ) * p->width + (int)clamped( x, 0, p->width - 1 )];
}

static void easu_direction( double weight, double before, double left, double middle, double right, double after,
                            double *dir_x, double *dir_y, double *length )
{
    const double least = 1.0 / 32768, x = right - left, y = after - before;  /* two shades alike but for rounding */

    *dir_x += x * weight;
    *dir_y += y * weight;
    *length += pow( clamped( fabs( x ) * reciprocal( fmax( least, fmax( fabs( right - middle ), fabs( middle - left ) ) ) ), 0, 1 ), 2 ) * weight;
    *length += pow( clamped( fabs( y ) * reciprocal( fmax( least, fmax( fabs( after - middle ), fabs( middle - before ) ) ) ), 0, 1 ), 2 ) * weight;
}

/* From where px, py falls among the picture's texels. */
static void cpu_easu( const struct cpu_picture *p, double px, double py, double out[3] )
{
    static const int taps[12][2] = { { 0, -1 }, { 1, -1 }, { -1, 1 }, { 0, 1 }, { 0, 0 }, { -1, 0 }, { 1, 1 }, { 2, 1 },
                                     { 2, 0 }, { 1, 0 }, { 1, 2 }, { 0, 2 } };
    int fx = floor( px ), fy = floor( py );
    double dir_x = 0, dir_y = 0, length = 0, total = 0, sum[3] = {0}, luma[4][4];
    double square, stretch, len_x, len_y, lobe, limit;

    px -= fx;
    py -= fy;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
        {
            const double *c = texel( p, fx + i - 1, fy + j - 1 );
            luma[j][i] = c[2] * 0.5 + c[0] * 0.5 + c[1];
        }
    for (int j = 1; j < 3; j++)
        for (int i = 1; i < 3; i++)
            easu_direction( (i == 1 ? 1 - px : px) * (j == 1 ? 1 - py : py), luma[j - 1][i], luma[j][i - 1], luma[j][i],
                            luma[j][i + 1], luma[j + 1][i], &dir_x, &dir_y, &length );
    square = dir_x * dir_x + dir_y * dir_y;
    if (square < 1.0 / 32768) dir_x = 1;
    else dir_x *= reciprocal_root( square ), dir_y *= reciprocal_root( square );
    length = pow( length * 0.5, 2 );
    stretch = (dir_x * dir_x + dir_y * dir_y) * reciprocal( fmax( fabs( dir_x ), fabs( dir_y ) ) );
    len_x = 1 + (stretch - 1) * length;
    len_y = 1 - 0.5 * length;
    lobe = 0.5 + (0.25 - 0.04 - 0.5) * length;
    limit = reciprocal( lobe );
    for (int t = 0; t < 12; t++)
    {
        const double *c = texel( p, fx + taps[t][0], fy + taps[t][1] );
        double ox = taps[t][0] - px, oy = taps[t][1] - py;
        double vx = (ox * dir_x + oy * dir_y) * len_x, vy = (oy * dir_x - ox * dir_y) * len_y;
        double d = fmin( vx * vx + vy * vy, limit );
        double w = (25.0 / 16 * pow( 0.4 * d - 1, 2 ) - 9.0 / 16) * pow( lobe * d - 1, 2 );

        for (int k = 0; k < 3; k++) sum[k] += c[k] * w;
        total += w;
    }
    for (int k = 0; k < 3; k++)
    {
        double a = texel( p, fx, fy )[k], b = texel( p, fx + 1, fy )[k];
        double c = texel( p, fx, fy + 1 )[k], d = texel( p, fx + 1, fy + 1 )[k];

        out[k] = clamped( sum[k] / total, fmin( fmin( a, b ), fmin( c, d ) ), fmax( fmax( a, b ), fmax( c, d ) ) );
    }
}

/* How far a pixel of the surface is from what EASU makes of the picture at
 * x, y of its place, place_w x place_h. Right over a texel it is the shader's
 * rounding that says from which side: either will do. */
static double off_easu( const struct cpu_picture *p, int x, int y, int place_w, int place_h, const unsigned char *pixel )
{
    double least = 255, want[3];

    for (int side = 0; side < 4; side++)
    {
        double off = 0;

        cpu_easu( p, (x + 0.5) * p->width / place_w - 0.5 + (side & 1 ? 1e-5 : -1e-5),
                  (y + 0.5) * p->height / place_h - 0.5 + (side & 2 ? 1e-5 : -1e-5), want );
        for (int k = 0; k < 3; k++) off = fmax( off, fabs( pixel[k] - want[k] * 255 ) );
        least = fmin( least, off );
    }
    return least;
}

static void cpu_rcas( const struct cpu_picture *p, int x, int y, double sharpness, double out[3] )
{
    const double *b = texel( p, x, y - 1 ), *d = texel( p, x - 1, y ), *e = texel( p, x, y ), *f_ = texel( p, x + 1, y );
    const double *h = texel( p, x, y + 1 );
    double lobe = -1;

    for (int k = 0; k < 3; k++)
    {
        double low = fmin( fmin( b[k], d[k] ), fmin( f_[k], h[k] ) ), high = fmax( fmax( b[k], d[k] ), fmax( f_[k], h[k] ) );
        double down = fmin( low, e[k] ) / fmax( 4 * high, 1.0 / 65536 );
        double up = (1 - fmax( high, e[k] )) / fmin( 4 * low - 4, -1.0 / 65536 );

        lobe = fmax( lobe, fmax( -down, up ) );
    }
    lobe = fmax( -0.1875, fmin( lobe, 0 ) ) * sharpness;
    for (int k = 0; k < 3; k++) out[k] = (lobe * (b[k] + d[k] + f_[k] + h[k]) + e[k]) * finer_reciprocal( 4 * lobe + 1 );
}

#endif
