# Work on surfaces (`src/ops_surface_work.cpp`)

Operations on source documents (`.uzsource`) that took a 3D program before. Tested by `surface_work_integration`. The comparisons with
the program they replace are in Assets3D, `Docs/analysis/blender-free/23-surface.md`.

## `geometry.picture` (`src/figure_picture.cpp`)

A posed or clothed figure from given cameras, clay or painted, drawn on the processor without a window. Sources `input` (the document)
and `cameras` (JSON); writes `<camera>.png` for every camera.

```json
{"cameras": {
  "poster": {"eye": [1.6, -2.4, 1.1], "target": [0, 0.1, 0.5], "lens": 60, "shift": [0.05, -0.03], "size": [768, 1152], "clip": "run", "frame": 5},
  "front": {"azimuth": 0, "elevation": 0, "target": [0, 0, 1], "width": 2.2, "size": [800, 1000]},
  "wave": {"azimuth": 30, "target": [0, 0, 1], "distance": 4, "lens": 85, "pose": {"upperarm_l": {"rotation": [0, 0.7071068, 0, 0.7071068]}}}},
 "hide": ["Helmet"]}
```

| Key of a camera | Meaning |
|---|---|
| `matrix`, or `eye`, or `azimuth` | exactly one: 16 numbers camera to world, row by row (looks along its -Z, +Y up); the place of the eye; the angle round `target` as in `geometry.clay`, with `elevation` and `distance` |
| `target`, `up` | where it looks and what is up (+Z) |
| `lens` with `sensor` (36), or `width` | millimetres; or metres across the picture, then the projection is parallel |
| `fit` | the side the sensor or `width` belongs to: the longer one, or `width`, `height` |
| `shift` | the picture moved over the sensor, parts of the fitted side |
| `size` | pixels; else `--size` for both sides |
| `near`, `far`, `key` | what is cut before and behind; the direction the main light comes from |
| `clip`, `frame` | a frame of a clip of the document |
| `pose` | the place of a bone in its parent, over that frame or the rest: `translation`, `rotation` (x, y, z, w) |

A camera may also be the array of `geometry.clay`. `--painted` takes colour, normal, ORM and emissive maps, alpha and two sides from the
materials (maps as PNG; `--directx-normals` when green runs down); without it plain clay. `--cut-out`: transparent round the figure, else
`--ground` (46). `--samples` (2 per axis), `--dome` (48 directions of soft light with shadows), `--threads` (4; the picture does not depend
on them). A camera that shows nothing fails (exit code 2). The report has the box of the figure, its pixels and the camera as it was used.
It is a picture to judge form, pose, fit and paint: nothing is mirrored in anything else, no light goes through skin.

Beside Blender (Cycles), a creature with maps in three frames of a run and at rest, two cameras with a lens and two parallel: 99.88 to
99.94 % of the pixels on the same side of the outline, its box at most one pixel off; a lens 2 % longer is off by 9.
