# A source document out of a `.blend` (`import.blend`)

One `.blend` in, one `.uzsource` out, by our own code: no Blender, no part of Blender. The table of structures (DNA) is read from the file itself,
so no version is assumed: files of 5.2 and 5.3 were read. Files of the format before Blender 5 are refused.

Code: `include/uzasset/blend_file.hpp` (container, Zstandard and gzip), `include/uzasset/blend_read.hpp`, `src/blend_read.cpp`, `src/blend_import_ops.cpp`.
Tests: `blend_read_tests` (against what Blender 5.3.1 said of `tests/fixtures/blend-read/experiment.blend`) and `blend_import_integration`.
The output: `source-document.md`.

## Use

```
UzAsset3D.exe op import.blend MODEL.blend --output-dir OUT
```

`OUT` must not exist yet. It gets `<name of the .blend>.uzsource` and `report.json`.

| Option | Effect |
|---|---|
| `--shown` | only the meshes that the view layer shows and a render keeps; if there is none, all of them |
| `--no-clips` | the actions stay behind |
| `--pictures` | pictures that lie inside the .blend are written to `OUT/pictures/`; the document names them by their file name |

## What comes along

- Every mesh as it is stored, in the world, in metres: points, faces, slots, UV and colour layers, values per point and per face, custom texts, normals
  (packed, free, or worked out from flat faces and sharp edges), weights.
- The skeleton with parents, lengths and deform flags; every action, sampled on every frame, with its markers.
- Materials with the values and linked pictures of their Principled node. Pictures are named relative to the folder of the .blend.
- In the report, not in the document: every object with its type, parent, matrix and what is shown; **sockets** (empties that hang from a bone, with
  their matrix relative to the bone at rest); pictures, with those that were not found; `not_carried`.

## What does not

- Modifiers are not applied. Each one except Armature is named under `not_carried`.
- Curves, hair curves, lights and cameras are only listed.
- **Refused, with the object and the reason:** shape keys, constraints, drivers and NLA tracks that move something, two skeletons, mirrored objects, a mesh
  hanging from a bone, data linked from another file, easings other than constant, linear and Bezier, F-curve modifiers other than cycles, layered
  actions with several layers or strips, a bone that inherits its scale in another way than "full" while its parent is scaled.

## No source of Blender

As with `blend-export.md`: names come from the DNA of files, values from files that were saved, behaviour from the experiment beside the test.

## Proof

Eleven finished files (ten creatures, one race model of five meshes; 21,589 to 232,590 points, up to 152 bones and 84 clips) against the document that a script inside
Blender 5.3 writes: names, points, corners, materials of faces and weights without any difference, UV within 3e-8, rest of the bones within 7e-6, clips within 6e-7.

Normals of a smooth mesh are computed again, as Blender does it, not read. At a few points (82 of 530,903, and 4 of the model with normals of its own) they lie more than 0.002 from Blender's: where thin faces or a fold make the
sum of the faces nearly cancel. The operation agrees with the sum in 64 bit to 1e-10; Blender's own value is the one that is off it.
