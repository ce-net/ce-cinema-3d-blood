# CE Cinema 3D engine contract

The only export entry point is [ce_cinema_render.py](bin/ce_cinema_render.py). Episode JSON contains data, names of known environments and optional camera keys. It cannot supply shell fragments, native library paths or executable code. Python coordinates composition, timing inputs, local speech synthesis and encoding. Blood owns mechanical ratios, joint bounds, the frame clock, chapter cues and type clearance. The C rasterizer owns native mesh construction, lighting and visibility.

## Blood planner

The package entry is `ce_cinema_3d.main`. With no arguments the executable checks the synchronous radius, native URI, framing and final frame. The producer passes `BPM FPS PORTRAIT CUT_0 ... CUT_N`. Portrait is 0 or 1. Cuts are absolute beat numbers. The executable emits 60 × FPS rows of 63 decimal integers, once per episode. There are no per-frame subprocesses.

| Columns, zero based | Meaning |
| --- | --- |
| 0–2 | Frame, chapter and beat |
| 3–5 | Beat pulse in thousandths, glitch flag and first-frame narration cue |
| 6–8 | Nozzle, 24-tooth driver and 36-tooth follower in millidegrees |
| 9–56 | Six eight-angle pose blocks, in degrees |
| 57–62 | Width, height and half-open title rectangle, left through bottom |

Pose blocks contain the left and right shoulders, elbows, hips and knees in that order. Angles start from down. Shoulder and hip angles swing toward +Z. Positive elbow flexion bends forward and positive knee flexion bends back.

The second mode accepts `boxes PORTRAIT` followed by four half-open ink rectangles per chapter. The compositor unions all positions of each animated caption before submitting them. Blood rejects unsafe layouts, including collisions, then returns the smallest edge or pairwise clearance. Each chapter can reuse the same screen area. The rule applies to typography. Moving objects, grids and lights may cross the frame edge.

## Geometry

- The mechanical model uses integer micrometres for module and nanometres for radii. Exact signed speed and ideal output torque remain ratios. Input bounds constrain every product before multiplication.
- Both shaft angles derive from absolute time. The 36-tooth shaft starts half a tooth out of phase. The native gear samples a 20° involute below and above the pitch circle, uses radial root relief, and sweeps a true annulus around the bore. It illustrates standard spur gearing. It omits cutter-specific root fillets, backlash and losses.
- The tether calculation solves for equal gravitational and co-rotation acceleration at the equator. Radius is measured from Earth's centre. Altitude subtracts the equatorial radius. The illustration compresses distance, rotates the equator through the anchor and marks synchronous altitude with a collar.
- The rocket model articulates the fins and rotates the bell and plume about one pivot. Gear speeds in the pump and climber are scaled for visibility. Flight and exhaust visuals are schematic.

## Native presentation

Coordinates are right-handed with +Y up, the character facing +Z, the gear in XY and the cylinder axis along Y. Geometry angles use radians except for vertical field of view and the joint override. Colors are packed RGB integer values. Frames are contiguous opaque BGRA8 on a little-endian worker.

The native ABI is single-render-thread. A caller supplies the plate, begins the frame, sets lens shift, draws opaque and emissive geometry, then ends the frame and reads status. Opaque triangles write reciprocal depth. Deferred emissive strokes see the final depth buffer. The next character consumes a joint override once. Shutdown releases depth and line buffers.

The grade uses separate source, destination and aligned scratch allocations. The producer asks the shader for the required scratch capacity once, reuses all three buffers, and composites cached RGBA glyph plates last. FFmpeg reads the resulting frame through a pipe. Full raw sequences never touch disk.

## Offline studio

[The studio](web/index.html) embeds the stage table shared with the native producer. It supplies mechanical focus points, actor placements and gear phase keys. The five WebGL2 boards use GPU geometry and short keyframed motion loops. They preview shape, camera and framing. They do not execute the full episode, the native grading pass, the audio mix or the VM. The studio needs neither a server nor remote assets. The capability manifest describes local entry points and required rights. Deployment and access enforcement belong to the host.
