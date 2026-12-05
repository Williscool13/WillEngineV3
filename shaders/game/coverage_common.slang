module coverage_common;

float PulseIntegral(float x, float p, float r)
{
    float shifted = x + r;
    float cell = floor(shifted / p);
    return cell * 2.0 * r + min(shifted - cell * p, 2.0 * r);
}

/** Fraction of [x - f/2, x + f/2] covered by pulses of half width r centred on multiples of p; a point test when f is 0. */
public float PulseCoverage(float x, float f, float p, float r)
{
    if (r <= 0.0) {
        return 0.0;
    }
    r = min(r, 0.5 * p);
    if (f < 1e-6) {
        return abs(x - p * round(x / p)) <= r ? 1.0 : 0.0;
    }
    return saturate((PulseIntegral(x + 0.5 * f, p, r) - PulseIntegral(x - 0.5 * f, p, r)) / f);
}

/** How far a pulse train is from resolved: 0 while its pulses and gaps span two pixels, 1 once either is under one. */
public float PulseDither(float f, float p, float r)
{
    float smallest = min(2.0 * r, p - 2.0 * r);
    return r <= 0.0 ? 0.0 : saturate(2.0 * f / max(smallest, 1e-6) - 1.0);
}

/** Thresholds at a half while the pattern is resolved, dithers once it is not. */
public bool CoverageTest(float cover, float noise, float dither)
{
    cover = cover < 0.02 ? 0.0 : cover > 0.98 ? 1.0 : cover;
    return cover > lerp(0.5, noise, dither);
}
