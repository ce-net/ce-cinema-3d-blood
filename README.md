# CE Cinema 3D

**v1.0.0 · MIT · Blood 0.0.26**  
One minute of mechanical animation from one JSON document. Render a landscape explainer or a vertical short from the same episode. The offline studio lives at `web/index.html`. Its native CE identifier is `ce://cinema-3d`.

## Quickstart

Open **[the studio](web/index.html)** in a WebGL2 browser. Select a world, drag to orbit, pinch or scroll to zoom, and scrub the 15-second motion study. Space toggles playback. Focus the canvas for arrow keys and zoom with + or −. Press R to reset. Switch aspect ratios to inspect title-safe guides and copy the matching render command. The page makes no network requests. Video export runs independently of the browser.

On an admitted little-endian Linux worker, install Blood 0.0.26 with its standard store and Clang 16+, GCC 12+, Python 3.10+, Fontconfig, DejaVu Sans and Mono, and FFmpeg 6+ with ffprobe, libx264, zscale and loudnorm. From the repository root, run

```sh
python3 -m pip install -r requirements.txt
python3 bin/ce_cinema_render.py \
  --spec episodes/viral-02-space-elevator-mechanics.json \
  --aspect 16x9 --out out/elevator.mp4 --kf-dir out/elevator
```

The producer builds the Blood executable and three shared libraries in `.build/` on first use. A Linux file lock serializes building and rendering per checkout. A successful export produces

- `out/elevator.mp4` with H.264 High, limited-range BT.709, 4:2:0 and stereo AAC at 48 kHz.
- `out/elevator/chapter-01.png` through `chapter-08.png`, decoded at chapter midpoints from the finished movie.
- `out/elevator.audit.json` with the frame count, duration, cut frames, font selections, box audit, voice coverage, final measured LUFS and true peak in dBTP, and timing statistics.

Use a separate output stem and stills directory per aspect. Exports replace matching files. An existing directory containing extra chapter PNGs fails preflight. Use `--aspect 9x16` for 720 × 1280. The landscape preset is 1280 × 720.

### Sound and type

The supplied v1.5 C rack synthesizes the score, impacts, transitions and ticks offline. The included episodes use 128 BPM. For automatic narration install Piper on the worker's PATH and place a local model and its matching configuration under `~/.local/share/piper-voices/`. Supported names are `en_US-lessac-medium` and `sv_SE-nst-medium`, each with `.onnx` and `.onnx.json` files. Choose a voice with `--voice` or the episode field. Provide the narration in that language. The renderer does no translation or model downloads.

`--no-voice`, absent Piper, or an incomplete model pair selects score-only audio. A failed synthesis or a line too long to fit safely stops the job. A 10 ms speech detector applies up to 8 dB of music ducking, with lookahead, hold and a smoothed release. Voice EQ, compression and short reflections precede the mix. Two-pass loudnorm starts from a lossless mix and verifies decoded AAC. Final export requires **−14.0 ± 0.3 LUFS and true peak ≤ −1.0 dBTP**.

Install static Orbitron Black, Oxanium ExtraBold, Rajdhani SemiBold and Geist Mono Medium faces for the intended typography. Use `--strict-fonts` to require them. Otherwise Fontconfig resolves DejaVu substitutes and the audit records the actual faces. The text compositor preflights every sliding ink envelope, including the changing chapter digits. The CRT and glow pass runs before the sharp text overlay. Missing glyphs, overlaps or clearances below 16 pixels stop the export.

## Architecture

```text
episodes/*.json ──→ bin/ce_cinema_render.py ────────────→ FFmpeg ──→ MP4 / PNG / audit
                           │                                ↑
                           ├─→ Blood plan and ink audit      │
                           │   mech · character · timeline   │
                           │   box_fit · main                │
                           ├─→ cinema_stage → C raster → FX → type
                           └─→ v1.5 C rack + Piper → mix → R128

web/index.html  [shared stage table] ──→ cinema_stage
                      └───────────────→ offline WebGL2 preview
```

The two aspect ratios use the same timeline, native renderer, source episodes and master chain. The studio presents simplified motion studies with authored keys. Export uses the Blood frame stream and full native primitives. See [the engine contract](ARCHITECTURE.md) for units, preview limits, buffer lifetimes and mechanical assumptions.

## Write an episode

Copy one of the [five examples](episodes/). Choose an integer `bpm` from 128 through 132, `fps` from 24 through 120, `duration_s` of 60, a `title`, a short `series` and a list of `chapters`. An optional `voice` selects the local model. Each chapter starts on an absolute beat. Begin at 0, allow at least four beats per chapter and leave the final beat count implicit. The scheduler rounds each beat to the nearest frame independently.

```json
{
  "beat": 12,
  "environment": "rocket_cutaway",
  "pose": 2,
  "title": "Look inside",
  "detail": "A pump feeds the chamber against high pressure.",
  "metric": "Feed system",
  "narration": "The pumps push propellant into a chamber already under pressure.",
  "camera": [[0.46, 0.17, 0, 6.5, -21, 2], [0.46, -0.05, 0.14, 2.4, 13, 16]]
}
```

`title`, `metric` and `detail` are on-screen copy. `narration`, `camera`, `pose` and `shot` are optional. A camera track has two to eight equally spaced keys. Each key supplies target x, y, z, distance, yaw in degrees and elevation in degrees. The default camera travels on a beat-accented orbit. Pose IDs are 0 explain, 1 walk, 2 point up, 3 hero stance, 4 console and 5 salute.

| Episode | Focus | Optional shot |
| --- | --- | --- |
| [01](episodes/viral-01-api-keys-vs-capabilities.json) | Vault and five interlocking gears | `breach` or `touch` in `vault_heist` |
| [02](episodes/viral-02-space-elevator-mechanics.json) | Equatorial tether and climber | Orbit in `space_elevator` |
| [03](episodes/viral-03-airbnb-for-compute-wasm.json) | Distributed compute | `split` in `compute_cluster` |
| [04](episodes/viral-04-mach6-rocket-mechanics.json) | Pump, fins and pivoting bell | Orbit in `rocket_cutaway` |
| [05](episodes/viral-05-new-internet-for-ai.json) | Peer transfers | `revoke` in `planetary_mesh` |

`capability_gears` and `cyber_city` also work in any chapter. The default shot is `orbit`. Technical scenes are illustrations. Access grants, signing, identity prompts and distributed jobs are visual subjects only. The renderer never performs those operations.

## Verify and measure on Linux

```sh
blood check
blood lint
blood test --engine vm
python3 -m unittest discover -s tests -p 'test_*.py'
python3 bin/ce_cinema_render.py --benchmark \
  --spec episodes/viral-04-mach6-rocket-mechanics.json --aspect 16x9
```

The VM tests cover kinematics, timing, poses, argument errors and framing. The Python suite checks rendered pixels, determinism, guard pixels, font clearance and audio envelopes. Benchmark mode warms the buffers and runs three identical sweeps through cuts and chapter midpoints. The MP4 receipt measures every frame. Compare maximum raster time and `frames_ge_10ms` at 1280 × 720 against the 10 ms target. Composite timing includes grading and type. End-to-end time includes audio, encoding and QC after planning starts. Two minutes per minute of video is a throughput target. Measure on the target worker before budgeting a batch.

## Pump Out 10+ 3D Viral Videos/Day

The following batch creates ten masters from five stories. Check a single master first, including its type, audible speech, decoded stills, metrics and opening seconds. Keep each output in its own directory.

```sh
set -eu
for spec in episodes/viral-*.json; do
  name=$(basename "$spec" .json)
  for aspect in 16x9 9x16; do
    stem="out/$name-$aspect"
    python3 bin/ce_cinema_render.py --spec "$spec" --aspect "$aspect" \
      --out "$stem.mp4" --kf-dir "$stem" --strict-fonts
  done
done
```

Review each receipt and chapter contact sheet or PNG sequence before distribution. Factor in the worker's measured encoding time, disk space and review time. This loop only writes local masters. It never uploads or publishes them.

## License

[MIT](LICENSE) covers the repository sources. Fonts, model weights, voice data and external tools retain their own licenses.
