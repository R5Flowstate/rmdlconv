# rmdlconv (R5Flowstate)

Converts Source / Respawn studio models between versions. This fork emits
**mdl_ v17** for the S21 client, **mdl_ v20** for the S30 client, and **v10 /
v54** for the S3 dedicated server. Upstream rmdlconv only targeted S3 (v54 /
rmdl v10).

Upstream: [r-ex/rmdlconv](https://github.com/r-ex/rmdlconv).

## What this fork adds

- **v19.1 / v16 -> v17** compact client path (`-targetversion 17`): keeps the
  modern on-disk shape, shrinks seqdesc/animdesc to S21 sizes.
- **v12.2 (S10) -> v17** client rebuild (`-v122 -targetversion 17`).
- **v8 -> v17** upgrade (animation gate flag).
- Collision: preserve `unk4_v54` (per-query-class part map, including `-1`
  sentinels), modern->legacy surface-prop remap, bone followers, phySize,
  16-byte `bvhOffset` alignment.
- Per-LOD switch distances carried through instead of zero-filled.
- v17 placeholder sequences match S21 refs (`paramindex -1`, flags `0x80000`).
- **S21 v17 -> S30 client v20** (`-targetversion 20`): 228 B header + 16 B
  per-LOD bone-state counts at offset 180, 16 B bone records with the linear
  block, u16 bone table and states, 116 B seqdesc / 48 B animdesc, Oodle Kraken
  `.vg` per group. `-s21vglayout` keeps S21 blend bytes for S21-recompiled
  skinning shaders.

Legacy S3 paths (Portal 2 v49 / TF2 v53 -> v54) remain.

## Usage

Drag-and-drop a `.mdl` / `.rmdl`, or:

```
rmdlconv.exe -convertmodel <file-or-dir> -targetversion 17 -outputdir <out>
```

- `-targetversion 17` - S21 client (v17)
- `-targetversion 20` - S30 client (v20), from any source the tool takes to v17
- `-targetversion 54` or `10` - S3 dedi (v54 / rmdl v10)
- `-s21vglayout` - with `-targetversion 20`: keep S21 blend bytes
- `-v122` — treat input as v12.2
- `-nopause` — close the console when done
- `-outputdir` — output directory

Animation in the model file is limited; S21 animated props go through
R5-AnimConv (`-o 21`) and RePak aseq/arig.

## Building

Open `rmdlconv.sln` and build x64 Release.
