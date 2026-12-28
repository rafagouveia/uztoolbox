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
| `light` | `studio` (default): three lamps and a soft sky; `rake`: one low lamp from the left and a dark sky, shows bumps and dents; `flat`: the same white light from every side, no lamp, nothing mirrored; `unlit`: the colour alone, as the map has it. The last two take no `key` |
| `clip`, `frame` | a frame of a clip of the document |
| `pose` | the place of a bone in its parent, over that frame or the rest: `translation`, `rotation` (x, y, z, w) |

A camera may also be the array of `geometry.clay`. `--painted` takes colour, normal, ORM and emissive maps, alpha and two sides from the
materials (maps as PNG; `--directx-normals` when green runs down); without it plain clay. `--cut-out`: transparent round the figure, else
`--ground` (46). `--samples` (2 per axis), `--dome` (48 directions of soft light with shadows), `--threads` (4; the picture does not depend
on them). A camera that shows nothing fails (exit code 2). The report has the box of the figure, its pixels and the camera as it was used.
It is a picture to judge form, pose, fit and paint: nothing is mirrored in anything else, no light goes through skin.

Beside Blender (Cycles), a creature with maps in three frames of a run and at rest, two cameras with a lens and two parallel: 99.88 to
99.94 % of the pixels on the same side of the outline, its box at most one pixel off; a lens 2 % longer is off by 9.

## `geometry.lay_on` (`src/surface_lay.cpp`)

One mesh laid on another, as the shrinkwrap modifier does: cloth out of the body, a low on its high. Sources `input` and `target` (documents)
and `how` (JSON); result `laid.uzsource`, the same points and faces in new places, normals and tangents turned with them.

| Key of `how` | Meaning |
|---|---|
| `mesh`, `target` | names, needed where a document has more than one mesh |
| `way` | `nearest` place (default), along the point's own `normal`, or along `axis` |
| `axis`, `back` | the direction; also backwards, whichever is nearer (true) |
| `side`, `distance` | `on` (default): at the distance, on the side where the point is. `outside`: only what is nearer than the distance, or inside, goes out to it. `above`: over the place, along the normal of the target |
| `normal` | for `above`: `smooth` (default), or `flat`, the normal of the whole face; then the steps of a coarse target show |
| `limit` | a point with farther to go keeps its place; 0: none |
| `region` | a `uzasset.region/1` as in `geometry.smooth`; a share between 0 and 1 goes that part of the way; share 0 stays bit for bit |
| `smooth` | rounds in which the net is evened and laid again |
| `settle` | with a distance: a point that came out too near to another part goes on, at most so often (8); 1 is one step, as Blender does |

Exit code 2: a point of the whole region is more than 0.05 mm from where it was asked to be (`off`: there is no room, as between two
thighs), a face turned over, or the region is empty; the file is written all the same. Points are laid, not faces: a coarse net may still
cut through a finer target.

Beside Blender (cloth of 11,112 points on a body of 214,048 faces): on the surface with a mask, outside at 6 mm and along an axis the same
to 0.0005 mm for 99 % of the points; the few others lie midway between two places equally near. `above` with `flat` is the
result that Blender gave on a target shaded smooth (99 % of the points within 0.1 mm at 7 mm; most of the others lie on an edge between two
faces); `smooth` is within 0.06 mm of what it gave on a target shaded flat.

## `geometry.footing` (`src/surface_footing.cpp`)

Where a figure can stand on a piece: a place near a point where all its feet find ground and its body stays out of it, leaning with that
ground. The pose is never changed. Sources `input` (document; every mesh of it is ground) and `how` (JSON); result `place.json`
(`uzasset.footing/1`): `stands`, and `place`, 3 rows of the matrix that takes points of the figure there, in metres.

| Key of `how` | Meaning |
|---|---|
| `near` | the point round which to look, needed |
| `feet`, `body` | points of the figure in metres, its own ground at z 0; at least three feet. Body points in the ground speak against a place |
| `facing` | where the figure's own -Y goes, as far as the ground lets it (0, -1, 0) |
| `up` | away from the surface (0, 0, 1); a wall is climbed with a level one |
| `reach`, `swing` | how far a try starts from `near` on each axis (0.5 m) and turns from `facing` (0.22 rad) |
| `steepest` | degrees between the found ground and `up` that are still taken (35) |
| `sink` | metres the figure goes into the ground (0.004) |
| `steps` | how often a try leans anew (5) |
| `chance` | numbers from 0 to 1, four for every try: the caller throws the dice, so the same file always gives the same place |

Best is the place whose feet are nearest to one plane; each body point more than 15 mm in the ground counts as 2 mm. The report tells the
tries that stood, the lean, and how high each foot is over the ground. Exit code 2: no try found ground under every foot. Three feet always
lie in one plane, so many places are equally good and rounding chooses: who needs the same place again keeps the matrix.

Beside the search in Blender that it replaces (a tick with three claws down on seven pieces, 500 tries each): the same place within 1 mm on
four; on three another place just as good.

## `geometry.cut` and `geometry.cut_with` (`src/surface_cut.cpp`)

A closed mesh in two closed halves: by a plane (`how`: `point`, `normal`), or by a closed mesh (`tool=`). `front.uzsource` is what lies before the plane or outside the tool, `behind.uzsource` the rest; what was cut open is
closed with new faces. `mesh` names one of several meshes, `material` the slot that the new faces get (it has to be in the mesh); they get a flat UV in metres, or that of the tool where it has one.

- Which side a point lies on is decided with exact signs, so the halves fit together at every edge. A tie (a corner on the surface, two new points within 1e-9 m) moves the tool by about 1e-7 m, five tries; `tries` and `tool_moved_mm` tell it.
- Faces that are not crossed stay as they were, polygons included, with UV, colours, weights and material; a new corner gets the mixture of its polygon.
- Several bodies in one mesh, also through each other, are cut each for itself and keep their hollows. A mesh that goes through itself exactly where the cut goes is refused; one that does so elsewhere is not.
- Refused (exit 1): an open mesh or tool, a tool turned inside out. Defect (exit 2): a half without faces, an open edge, halves whose volume is not that of the whole to 1e-6.
- The volume of a polygon that is not flat depends on how it is split; the numbers here use the split of the cut itself.

## `geometry.tangents` (`src/tangent_check.cpp`)

Source `input`; no mesh is written. Looks at the tangents a document brings (`import.fbx` carries those of an FBX), or makes them with MikkTSpace from the first UV layer, with smooth normals where the mesh has none.

- `missing`: shorter than 0.5, not a number, or a side that is not 1 or -1. UzPainter refuses a whole piece for one of them.
- `mirrored`: the side is not the one of the UV: 1 where the face runs the same way round in the UV, -1 where it is mirrored there. When all faces of a file are mirrored, it was written for the other direction of V.
- `normal`: a normal whose length is more than 0.01 off 1.

A missing one mostly comes from a triangle that the normal of its corner sees edge-on. Cure: move that point 0.5 mm along the mean of the normals round it, in the low, before the bake.
`bad.json` lists every bad corner with mesh, face, corner, vertex and place; any one is a defect (exit code 2).

## `geometry.subdivide` and `geometry.shell` (`src/surface_grow.cpp`)

Sources `input` and `how`; every other mesh of the document stays as it is. Normals are made anew (smooth, by the angle at each vertex) where the mesh had some; tangents go.

`geometry.subdivide` writes `finer.uzsource`: Catmull-Clark, every corner of a face becomes a quad. `how`:

| key | meaning |
|---|---|
| `mesh` | which one; may be left out when there is only one |
| `levels` | 1 to 4, default 1 |
| `limit` | default true: the points lie where endless levels would bring them. false: on the net of the last level |
| `border` | `smooth` (default): an open border becomes a smooth curve, its corners round. `keep`: it stays |
| `uv` | `smooth` (default): the inside of an island is smoothed as the surface is and its border stays straight. `straight`: everything halved |

The defaults are those of the subdivision modifier of the program it replaces. The old points stay the first ones, in their order. Weights, colours and real numbers go over in a straight line, whole numbers by majority;
materials and numbers of faces are those of the face. There are no creases. Points that lie there twice along a border (split at the UV) are refused, because the surface would tear open: join them first.

`geometry.shell` writes `shell.uzsource`. `how`: `mesh`, `thickness` in metres, `side` (1, default: the new surface lies outside of the given one; -1: inside; 0: half and half). Outer side first, then the inner one,
then the rim, one quad for each open edge with the UV of the border, so without an area there. `folded_faces` counts faces that turn over because the bend is tighter than the thickness. An edge without two faces is a defect (exit code 2).
