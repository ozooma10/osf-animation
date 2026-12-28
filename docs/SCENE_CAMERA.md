# Scene Camera Controls & Settings

When a scene includes the player and uses OSF's default `scene_orbit` posture, the camera frames the cast automatically, avoids walls and ceilings, and glides smoothly back into third-person or first-person when the scene ends.

**Aboard a ship in space**, OSF skips `scene_orbit` and keeps the native camera. It temporarily disables third-person camera collision so you can turn and zoom in tight spaces such as bunks. Collision returns to its previous setting when the scene ends, the camera policy changes, or you leave space. This change is in memory only. Landed ships use normal orbit.

When you enter free camera through OSF on foot aboard a ship in space, OSF restores the cabin lights that Starfield switches off for the flight view. This applies to the free-camera hotkey and authored `freefly` scenes. Piloting and the game's own `tfc` command are unchanged.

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

## OSF Settings (`OSF Settings → OSF Animation`)

All camera preferences update live (including mid-scene):

| Setting | Section | Default | Description |
| --- | --- | --- | --- |
| **Orbit sensitivity** | Camera | `1.0` (`0.25–3.0`) | Multiplier on mouse and right-stick orbit speed (`1.0` matches Starfield's Controls sensitivity). |
| **Camera smoothing** | Camera | `Cinematic` | Spring damping feel: **Snappy** (fastest response), **Cinematic** (balanced default), or **Silky** (heaviest glide). |
| **Wall and ceiling collision** | Advanced | `On` | Swept-sphere wall/ceiling pull-in and smart unobstructed entry side. Turn off for unrestricted clipping in tight interiors. |
| **Seamless scene exit** | Advanced | `On` | Smooth third-person / first-person exit glides. Turn off for instant POV restoration. |

Vertical orbit look follows the invert setting in Starfield's Controls menu. The orbit opens at 2.8 m and widens automatically to fit larger casts.

The **Toggle free camera** binding itself lives under **OSF Settings → OSF Animation → Controls - Playback** (defaults to `Mouse 3` / `R3`).
