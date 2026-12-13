# AVIF and HEIF still fixtures

The installed Images consumer tests these checked-in fixture bytes without
requiring encoders on the test host. They were encoded with `avifenc` and
`heif-enc` from synthetic PNGs.

- `p3` is a 64×48 Display P3 image with sRGB transfer at 10 bits. The source
  quadrants are red, blue, white and RGB (0, 128, 0). AVIF declares 90° counterclockwise
  rotation followed by horizontal mirroring. HEIF declares 90° clockwise
  rotation followed by horizontal mirroring. FFmpeg and `heif-dec` produced
  matching 48×64 geometry and quadrant order.
- `primary-second` contains the quadrant image and a 96×48 yellow sRGB image.
  The primary item index was set to the latter. `heif-info` confirms item 2
  is primary for both containers.
- `alpha` contains sRGB (64, 128, 192) at half opacity in a 10-bit image.
- `pq` and `hlg` declare BT.2020 with PQ and HLG transfer, respectively, at
  10 bits. The consumer must reject them without delivering pixels.
