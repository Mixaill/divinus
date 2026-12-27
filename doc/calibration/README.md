# SIP-K585K5 fixed-light colour calibration

[IMX585 Linear RAW12, 3840 × 2160 at 30 fps](sip-k585k5-linear-grey-2178.json)
pairs manual white balance with a 3 × 3 colour correction matrix. This is
a measured example for a single lighting setup. It requires an external
Hi3519DV500 ISP profile loader. Divinus does not load this file implicitly.

The WB values in R, Gr, Gb, B order are `[256, 258, 258, 916] / 256`.
The matrix operates on white-balanced linear RGB. Each row represents
one output channel in R, G, B order. Divide the following values by 256.

```text
 394   -77   -61
-171   475   -48
  33  -233   456
```

In the JSON, a matrix word uses bit 15 for the sign and the low 15 bits
for the magnitude. Each decoded row sums to 256. The `base` array is the
expected original automatic CCM table and allows the loader to restore it.
In `table`, the 2178 entry replaces the nearest original entry, 2364.
The key is the median camera AWB estimate rounded to kelvin. The illuminant
was not measured with a spectrometer.

Only apply this preset on the specified Linear mode after checking the
original table. Select the measured matrix explicitly with saturation
scaling disabled. The two Clear HDR modes share the original table and
require their own colour calibration. Keep automatic WB and CCM for other
lighting conditions.

WB comes from four regions of the large grey card on two frames. All
24 ColorChecker Classic patches on those frames contribute to the CCM.
On a third frame of the same scene, mean CIEDE2000 decreased from 3.89
with the six-neutral WB calibration to 3.60 with this preset. Error
decreased on 16 patches. The largest error rose from 8.94 to 9.26 on red
(patch 15). These figures describe a linear RAW model. An encoded video
comparison on hardware is still pending.
