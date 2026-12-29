/* SPDX-License-Identifier: MIT */
/* MDCT of AAC (ISO/IEC 14496-3, 4.6.11): X[k] = sum_n z[n] cos(2 pi / N (n + n0)(k + 1/2)), n0 = N/4 + 1/2.
 * Folded to a DCT-IV of length N/2, done by a complex FFT of length N/4, eight values at a time:
 * long (N = 2048) 512 = 8 x 64, short (N = 256) eight windows side by side. */
static LXA_ALIGN(32) float md_pre[2][512], md_post[2][512], md_tw[2][512];      /* long: re, im */
static float md_spre[2][64], md_spost[2][64], md_w64[2][64];                    /* short */

static void mdct_init(void) {
    const double PI = 3.14159265358979323846;
    for (int n = 0; n < 512; ++n) {
        const double a = -PI * (4.0 * n + 1.0) / 4096.0, b = -PI * n / 1024.0, c = -2.0 * PI * (n >> 3) * (n & 7) / 512.0;
        md_pre[0][n] = (float)cos(a); md_pre[1][n] = (float)sin(a);
        md_post[0][n] = (float)cos(b); md_post[1][n] = (float)sin(b);
        md_tw[0][n] = (float)cos(c); md_tw[1][n] = (float)sin(c);
    }
    for (int n = 0; n < 64; ++n) {
        const double a = -PI * (4.0 * n + 1.0) / 512.0, b = -PI * n / 128.0, c = -2.0 * PI * (n >> 3) * (n & 7) / 64.0;
        md_spre[0][n] = (float)cos(a); md_spre[1][n] = (float)sin(a); md_spost[0][n] = (float)cos(b); md_spost[1][n] = (float)sin(b);
        md_w64[0][n] = (float)cos(c); md_w64[1][n] = (float)sin(c);
    }
}

#define AD(a, b) v8_add(a, b)
#define SB(a, b) v8_sub(a, b)
#define ML(a, b) v8_mul(a, b)

/* DFT of length 8 over eight vectors, output in natural order */
INL void dft8(v8* r, v8* m) {
    const v8 c = v8_set1(0.70710678118654752f);
#define D4(ar, ai, br, bi, cr, ci, dr, di, o0, o1, o2, o3) do { \
        const v8 t0r = AD(ar, cr), t0i = AD(ai, ci), t1r = SB(ar, cr), t1i = SB(ai, ci), t2r = AD(br, dr), t2i = AD(bi, di), t3r = SB(br, dr), t3i = SB(bi, di); \
        r[o0] = AD(t0r, t2r); m[o0] = AD(t0i, t2i); r[o2] = SB(t0r, t2r); m[o2] = SB(t0i, t2i); \
        r[o1] = AD(t1r, t3i); m[o1] = SB(t1i, t3r); r[o3] = SB(t1r, t3i); m[o3] = AD(t1i, t3r); } while (0)
    const v8 s0r = AD(r[0], r[4]), s0i = AD(m[0], m[4]), d0r = SB(r[0], r[4]), d0i = SB(m[0], m[4]);
    const v8 s1r = AD(r[1], r[5]), s1i = AD(m[1], m[5]), d1r = SB(r[1], r[5]), d1i = SB(m[1], m[5]);
    const v8 s2r = AD(r[2], r[6]), s2i = AD(m[2], m[6]), d2r = SB(r[2], r[6]), d2i = SB(m[2], m[6]);
    const v8 s3r = AD(r[3], r[7]), s3i = AD(m[3], m[7]), d3r = SB(r[3], r[7]), d3i = SB(m[3], m[7]);
    const v8 e1r = ML(c, AD(d1r, d1i)), e1i = ML(c, SB(d1i, d1r)), e2r = d2i, e2i = v8_neg(d2r), e3r = ML(c, SB(d3i, d3r)), e3i = ML(v8_neg(c), AD(d3i, d3r));
    D4(s0r, s0i, s1r, s1i, s2r, s2i, s3r, s3i, 0, 2, 4, 6);
    D4(d0r, d0i, e1r, e1i, e2r, e2i, e3r, e3i, 1, 3, 5, 7);
#undef D4
}

/* Eight DFTs of length 64 side by side (one per lane) */
static void dft64(v8* r, v8* m) {
    v8 yr[64], yi[64];
    for (int b = 0; b < 8; ++b) {
        v8 tr[8], ti[8];
        for (int a = 0; a < 8; ++a) { tr[a] = r[8 * a + b]; ti[a] = m[8 * a + b]; }
        dft8(tr, ti);
        for (int p = 0; p < 8; ++p) {
            const v8 wr = v8_set1(md_w64[0][8 * b + p]), wi = v8_set1(md_w64[1][8 * b + p]);
            yr[8 * p + b] = SB(ML(tr[p], wr), ML(ti[p], wi)); yi[8 * p + b] = AD(ML(tr[p], wi), ML(ti[p], wr));
        }
    }
    for (int p = 0; p < 8; ++p) {
        dft8(yr + 8 * p, yi + 8 * p);
        for (int q = 0; q < 8; ++q) { r[p + 8 * q] = yr[8 * p + q]; m[p + 8 * q] = yi[8 * p + q]; }
    }
}

INL v8 v8_even_down(const float* p) { return v8_rev(v8_even(p - 14)); }      /* p[0], p[-2] .. p[-14] */

/* z: 2048 windowed samples (8 more readable), X: 1024 lines */
static void mdct_long(const float* z, float* X) {
    v8 r[64], m[64], or_[64], oi[64];
    for (int k = 0; k < 64; ++k) {
        const int n = 8 * k;
        v8 re, im;
        const v8 pr = v8_load(md_pre[0] + n), pi = v8_load(md_pre[1] + n);
        if (k < 32) {
            re = SB(v8_neg(v8_even_down(z + 1535 - 2 * n)), v8_even(z + 1536 + 2 * n)); im = SB(v8_even_down(z + 511 - 2 * n), v8_even(z + 512 + 2 * n));
        } else {
            re = SB(v8_even(z + 2 * n - 512), v8_even_down(z + 1535 - 2 * n)); im = SB(v8_neg(v8_even(z + 512 + 2 * n)), v8_even_down(z + 2559 - 2 * n));
        }
        r[k] = SB(ML(re, pr), ML(im, pi)); m[k] = AD(ML(re, pi), ML(im, pr));
    }
    dft64(r, m);
    for (int t = 0; t < 8; ++t) {
        v8 a[8], b[8];
        for (int j = 0; j < 8; ++j) {
            const int k = 8 * t + j;
            const v8 tr = v8_load(md_tw[0] + 8 * k), ti = v8_load(md_tw[1] + 8 * k);
            a[j] = SB(ML(r[k], tr), ML(m[k], ti)); b[j] = AD(ML(r[k], ti), ML(m[k], tr));
        }
        v8_transpose(a); v8_transpose(b);
        dft8(a, b);
        for (int q = 0; q < 8; ++q) {
            const int k = 8 * q + t;
            const v8 pr = v8_load(md_post[0] + 8 * k), pi = v8_load(md_post[1] + 8 * k);
            or_[k] = SB(ML(a[q], pr), ML(b[q], pi)); oi[k] = v8_neg(AD(ML(a[q], pi), ML(b[q], pr)));
        }
    }
    for (int k = 0; k < 64; ++k) v8_store_zip(X + 16 * k, or_[k], v8_rev(oi[63 - k]));      /* X[2 k] = re, X[1023 - 2 k] = -im */
}

/* z[256], X[128]; lane w = window w */
static void mdct_short8(const v8* z, v8* X) {
    v8 r[64], m[64];
    for (int n = 0; n < 64; ++n) {
        v8 re, im;
        const v8 pr = v8_set1(md_spre[0][n]), pi = v8_set1(md_spre[1][n]);
        if (n < 32) { re = SB(v8_neg(z[191 - 2 * n]), z[192 + 2 * n]); im = SB(z[63 - 2 * n], z[64 + 2 * n]); }
        else { re = SB(z[2 * n - 64], z[191 - 2 * n]); im = SB(v8_neg(z[64 + 2 * n]), z[319 - 2 * n]); }
        r[n] = SB(ML(re, pr), ML(im, pi)); m[n] = AD(ML(re, pi), ML(im, pr));
    }
    dft64(r, m);
    for (int k = 0; k < 64; ++k) {
        const v8 pr = v8_set1(md_spost[0][k]), pi = v8_set1(md_spost[1][k]);
        X[2 * k] = SB(ML(r[k], pr), ML(m[k], pi));
        X[127 - 2 * k] = v8_neg(AD(ML(r[k], pi), ML(m[k], pr)));
    }
}
#undef AD
#undef SB
#undef ML
