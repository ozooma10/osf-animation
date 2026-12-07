# Scene Camera Controls & Settings

When a scene includes the player and uses OSF's default `scene_orbit` posture, the camera frames the cast automatically, avoids walls and ceilings, and glides smoothly back into third-person or first-person when the scene ends.

## Controls

| Action | Mouse & Keyboard | Controller |
| --- | --- | --- |
| Orbit around cast | Move mouse | Right stick |
| Zoom in / out | Mouse wheel | RB / LB |
| Screen-space framing offset | Hold RMB + drag mouse | Left stick |
| Raise / lower focus (hips ↔ face) | `W` / `S` | RT / LT |
| Switch focus actor (left ↔ center ↔ right) | `A` / `D` | D-pad Left / Right |
| Recenter framing, focus, and height | `R` or double-click RMB | L3 (click left stick) |
| Toggle native free-fly camera | Middle mouse (rebindable) | R3 (click right stick) |

### Behavior Highlights
- **Bone-locked focus (`W`/`S` and `A`/`D`):** Focus height glides directly along each actor's live hips-to-head bones so framing stays natural whether actors are standing, kneeling, seated, or lying down. Tapping `A` or `D` (or D-pad Left / Right) steps focus in screen space relative to your current camera angle.
- **Softly leashed framing (Hold RMB / Left stick):** Offset the composition freely in screen space; the offset resists gently near its leash boundary and never slides behind solid walls. Double-click RMB or press `R` / L3 to smoothly recenter.
- **Wall & ceiling collision:** On scene start, OSF picks an unobstructed side (or clear corridor direction in tight rooms). During orbit, the camera pulls in quickly on contact and glides back out gently once space clears. Scrolling in while wall-clamped responds on the first notch.
- **Seamless free-fly handoff (MMB / R3):** Toggling free-fly starts right at your live orbit shot with zero jump; toggling back swoops smoothly into your retained orbit framing (preserving actor focus, height, and offset). Ending a scene while in free-fly glides cleanly back into gameplay.
- **Seamless scene exit:** Exiting to third-person glides back onto your character while preserving your orbit heading and prior zoom. Exiting to first-person swoops smoothly into eye level before switching to first-person view.

## OSF Settings (`OSF Settings → OSF Animation → Camera`)

All camera preferences update live (including mid-scene):

| Setting | Default | Description |
| --- | --- | --- |
| **Orbit sensitivity** | `1.0` (`0.25–3.0`) | Multiplier on mouse and right-stick orbit speed (`1.0` matches Starfield's Controls sensitivity). |
| **Camera smoothing** | `Cinematic` | Spring damping feel: **Snappy** (fastest response), **Cinematic** (balanced default), or **Silky** (heaviest glide). |
| **Default orbit distance** | `2.8 m` (`1.0–6.0 m`) | Opening orbit distance (automatically expands to fit wider multi-actor casts). |
| **Wall and ceiling collision** | `On` | Swept-sphere wall/ceiling pull-in and smart unobstructed entry side. Turn off for unrestricted clipping in tight interiors. |
| **Seamless scene exit** | `On` | Smooth third-person / first-person exit glides. Turn off for instant POV restoration. |
| **Invert vertical look** | `Follow game setting` | Uses Starfield's Controls menu by default, or force **Normal** / **Inverted** for scene orbit independently. |

The **Toggle free camera** binding itself lives under **OSF Settings → OSF Animation → Controls - Playback** (defaults to `Mouse 3` / `R3`).
