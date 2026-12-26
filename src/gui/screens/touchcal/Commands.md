# Touch panel calibration commands

- `touch.calibrationPoint` carries target index 0–2 in `a` and the panel's raw X and Y in `b` and `c`.
- `touch.calibrate` carries a fourth raw X and Y in `b` and `c`. The app fits the three outer targets and checks this independent centre tap before saving or applying the new map.
