#include "Check.h"

#include "Camera/OrbitCamera.h"
#include "Camera/ShipCamera.h"
#include "Input/InputRouting.h"

#include <cmath>
#include <limits>
#include <numbers>

using OSF::Camera::OrbitActorAnchor;
using OSF::Camera::OrbitCamera;
using OSF::Camera::OrbitConfig;
using OSF::Camera::OrbitDirectionToAngles;
using OSF::Camera::OrbitEnterSeed;
using OSF::Camera::OrbitExitGlide;
using OSF::Camera::OrbitInput;
using OSF::Camera::OrbitLookDirection;
using OSF::Camera::OrbitPose;
using OSF::Camera::OrbitSmoothingPreset;
using OSF::Camera::OrbitToStarfieldAngles;
using OSF::Camera::OrbitUserSettings;
using OSF::Camera::Quat4;
using OSF::Camera::SmoothDamp;
using OSF::Camera::Vec3;
using OSF::Test::Check;
using OSF::Test::Finish;

namespace
{
	bool Near(float a_a, float a_b, float a_eps = 1e-3f)
	{
		return std::abs(a_a - a_b) <= a_eps;
	}

	float Dist(const Vec3& a_a, const Vec3& a_b)
	{
		const float dx = a_a.x - a_b.x;
		const float dy = a_a.y - a_b.y;
		const float dz = a_a.z - a_b.z;
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	}

	OrbitEnterSeed MakeStandingPairSeed()
	{
		OrbitEnterSeed seed;
		seed.castCentroid = { 10.0f, 20.0f, 1.15f };
		seed.castFloorZ = 0.0f;
		seed.castSpread = 0.45f;
		seed.hasLongAxis = true;
		seed.longAxisX = 0.0f;
		seed.longAxisY = 0.8f;  // pair faces along +/-Y -> side-on views are +/-pi/2
		seed.fallbackHeading = 0.1f;
		seed.fallbackOrigin = { 10.0f, 19.6f, 0.0f };
		return seed;
	}
}

int main()
{
	constexpr float kPi = std::numbers::pi_v<float>;

	// 1. Critically damped spring: exact frame-rate independence and zero overshoot from rest.
	{
		float x60 = 0.0f, v60 = 0.0f;
		float x120 = 0.0f, v120 = 0.0f;
		float xSingle = 0.0f, vSingle = 0.0f;
		constexpr float kTarget = 1.0f;
		constexpr float kTau = 0.05f;

		for (int i = 0; i < 6; ++i) {
			SmoothDamp(x60, v60, kTarget, kTau, 0.010f);
			Check(x60 <= kTarget + 1e-6f, "critically damped spring does not overshoot at 100 Hz");
		}
		for (int i = 0; i < 12; ++i) {
			SmoothDamp(x120, v120, kTarget, kTau, 0.005f);
		}
		SmoothDamp(xSingle, vSingle, kTarget, kTau, 0.060f);

		Check(Near(x60, x120, 1e-4f) && Near(x60, xSingle, 1e-4f),
			"critically damped spring is exact and frame-rate independent");
		Check(Near(v60, v120, 1e-3f) && Near(v60, vSingle, 1e-3f),
			"critically damped spring velocity is frame-rate independent");
		Check(x60 > 0.65f && x60 < 0.85f, "critically damped spring settles cleanly around 1.2 * tau");
	}

	// 2. Seamless entry from live camera pose: frame 0 matches live camera position & forward.
	{
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		seed.hasLiveCamera = true;
		seed.liveCameraPos = { 10.2f, 18.0f, 1.65f };
		seed.liveCameraFwd = OrbitLookDirection(0.15f, -0.22f);

		cam.Enter(seed);
		const OrbitPose p0 = cam.Step(0.0f, {});
		Check(Dist(p0.position, seed.liveCameraPos) < 1e-3f,
			"fresh orbit enter seeds frame 0 at the exact live camera position");
		Check(Dist(p0.forward, seed.liveCameraFwd) < 1e-3f,
			"fresh orbit enter seeds frame 0 with the exact live camera forward");
		Check(cam.IsReframing(), "fresh enter begins a smooth reframe swoop");

		// Let the opening swoop settle onto side-on framing.
		OrbitPose settled = p0;
		for (int i = 0; i < 180; ++i) {
			settled = cam.Step(1.0f / 60.0f, {});
		}
		Check(!cam.IsReframing(), "opening swoop settles cleanly");
		Check(Dist(settled.pivot, seed.castCentroid) < 0.02f, "opening swoop centers on the cast centroid");
		Check(Near(std::abs(cam.Azimuth()), 0.5f * kPi, 0.03f), "opening swoop lands side-on to the cast axis");
	}

	// 3. Interrupting an opening swoop with mouse input must claim ownership without yanking toward old target.
	{
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		seed.hasLiveCamera = true;
		seed.liveCameraPos = { 10.0f, 17.5f, 1.5f };
		seed.liveCameraFwd = OrbitLookDirection(0.0f, -0.2f);
		cam.Enter(seed);

		// Advance partway through the swoop (still far from +-pi/2).
		for (int i = 0; i < 8; ++i) {
			(void)cam.Step(1.0f / 60.0f, {});
		}
		const float azBeforeNudge = cam.Azimuth();
		Check(std::abs(azBeforeNudge) < 0.6f, "camera is partway through the opening swoop");

		// Tiny mouse nudge interrupts the swoop.
		OrbitInput nudge;
		nudge.mouseDx = 2.0f;
		(void)cam.Step(1.0f / 60.0f, nudge);
		Check(cam.UserSteered(), "mouse nudge marks user steering");
		Check(Near(cam.TargetAzimuth(), azBeforeNudge - 2.0f * cam.Config().baseYawSens, 0.02f),
			"interrupting swoop claims ownership at current azimuth instead of yanking to auto-reframe target");

		for (int i = 0; i < 30; ++i) {
			(void)cam.Step(1.0f / 60.0f, {});
		}
		Check(std::abs(cam.Azimuth() - azBeforeNudge) < 0.08f,
			"camera settles near the interrupted angle instead of finishing the abandoned swoop");
	}

	// 4. Mouse sensitivity scaling, GTA pitch ratio, Y-inversion, and pole cushion.
	{
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		cam.Enter(seed);
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		const float az0 = cam.Azimuth();
		const float el0 = cam.Elevation();
		OrbitInput in;
		in.mouseDx = 100.0f;
		in.mouseDy = 100.0f;
		in.mouseSensScale = 0.5f;
		(void)cam.Step(1.0f / 60.0f, in);

		const float dAz = az0 - cam.TargetAzimuth();
		const float dEl = cam.TargetElevation() - el0;
		Check(Near(dAz, 100.0f * cam.Config().baseYawSens * 0.5f, 1e-4f),
			"mouse yaw scales with Starfield INI sensitivity ratio");
		Check(Near(dEl, dAz * cam.Config().pitchSensRatio, 1e-4f),
			"mouse pitch applies calmer pitchSensRatio");

		// Push toward the upper pole and verify pole cushion slows approach, but leaves escape fast.
		for (int i = 0; i < 60; ++i) {
			OrbitInput up;
			up.mouseDy = 15.0f;
			(void)cam.Step(1.0f / 60.0f, up);
		}
		const float nearPole = cam.TargetElevation();
		Check(nearPole <= cam.Config().elevMax + 1e-5f, "elevation clamps cleanly at elevMax");
		Check(nearPole > cam.Config().elevMax - cam.Config().poleCushionBand, "camera reached pole cushion band");

		// Stepping away from the pole must get full un-attenuated gain.
		OrbitInput away;
		away.mouseDy = -10.0f;
		(void)cam.Step(1.0f / 60.0f, away);
		const float awayStep = nearPole - cam.TargetElevation();
		Check(Near(awayStep, 10.0f * cam.Config().baseYawSens * cam.Config().pitchSensRatio, 1e-4f),
			"moving away from the pole uses full un-cushioned gain");

		// Inverted Y flips vertical response.
		const float beforeInv = cam.TargetElevation();
		OrbitInput inv;
		inv.mouseDy = 20.0f;
		inv.invertY = true;
		(void)cam.Step(1.0f / 60.0f, inv);
		Check(cam.TargetElevation() < beforeInv, "invertY reverses vertical orbit direction");
	}

	// 5. Multiplicative zoom and close-up minimum radius.
	{
		OrbitCamera cam;
		cam.Enter(MakeStandingPairSeed());
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		const float r0 = cam.TargetRadius();
		OrbitInput zoomIn;
		zoomIn.mouseWheel = 1.0f;
		(void)cam.Step(1.0f / 60.0f, zoomIn);
		const float r1 = cam.TargetRadius();
		Check(Near(r1 / r0, cam.Config().wheelZoomFactor, 1e-4f),
			"scroll wheel applies multiplicative zoom factor");

		for (int i = 0; i < 40; ++i) {
			(void)cam.Step(1.0f / 60.0f, zoomIn);
		}
		Check(Near(cam.TargetRadius(), cam.Config().minRadius, 1e-4f) && cam.Config().minRadius < 0.75f,
			"zoom reaches close-up minimum radius");
	}

	// 6. Gamepad right-stick radial deadzone, non-linear curve, and full-deflection boost.
	{
		OrbitCamera cam;
		cam.Enter(MakeStandingPairSeed());
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		const float az0 = cam.TargetAzimuth();
		OrbitInput insideDz;
		insideDz.padRightX = 0.08f;
		insideDz.padRightY = 0.06f;  // hypot = 0.10 < 0.12
		(void)cam.Step(1.0f / 60.0f, insideDz);
		Check(Near(cam.TargetAzimuth(), az0, 1e-6f), "stick inside radial deadzone produces zero rotation");

		OrbitInput gentle;
		gentle.padRightX = 0.56f;  // normalized mag = 0.5 -> quadratic = 0.25
		(void)cam.Step(0.1f, gentle);
		const float gentleDelta = std::abs(cam.TargetAzimuth() - az0);

		const float az1 = cam.TargetAzimuth();
		OrbitInput full;
		full.padRightX = 1.0f;
		(void)cam.Step(0.1f, full);
		const float fullInitialDelta = std::abs(cam.TargetAzimuth() - az1);
		Check(fullInitialDelta > gentleDelta * 3.5f, "non-linear stick curve gives precision at mid-tilt and speed at full tilt");

		// Sustained full deflection ramps boost higher than initial full deflection.
		for (int i = 0; i < 6; ++i) (void)cam.Step(0.1f, full);
		const float az2 = cam.TargetAzimuth();
		(void)cam.Step(0.1f, full);
		const float boostedDelta = std::abs(cam.TargetAzimuth() - az2);
		Check(boostedDelta > fullInitialDelta * 1.15f, "sustained full stick deflection engages turn boost");
	}

	// 7. Live deadzoned bone-centroid tracking: rejects idle wobble, smoothly tracks pose height changes.
	{
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		cam.Enter(seed);
		for (int i = 0; i < 180; ++i) (void)cam.Step(1.0f / 60.0f, {});
		const Vec3 settledPivot = cam.TrackedPivot();

		// Cyclic +/-2.5 cm breathing/sway inside the 4 cm leash must not move the pivot.
		for (int i = 0; i < 60; ++i) {
			OrbitInput breathe;
			breathe.hasLiveCentroid = true;
			const float phase = static_cast<float>(i) * 0.25f;
			breathe.liveCentroid = {
				seed.castCentroid.x + 0.02f * std::sin(phase),
				seed.castCentroid.y + 0.02f * std::cos(phase),
				seed.castCentroid.z + 0.025f * std::sin(phase * 1.5f)
			};
			(void)cam.Step(1.0f / 60.0f, breathe);
		}
		Check(Dist(cam.TrackedPivot(), settledPivot) < 0.005f,
			"deadzone leash rejects +/-2.5 cm idle animation wobble");

		// Transition to kneeling (z drops from 1.15 m to 0.72 m).
		for (int i = 0; i < 150; ++i) {
			OrbitInput kneel;
			kneel.hasLiveCentroid = true;
			kneel.liveCentroid = { seed.castCentroid.x, seed.castCentroid.y, 0.72f };
			(void)cam.Step(1.0f / 60.0f, kneel);
		}
		Check(Near(cam.TrackedPivot().z, 0.72f + cam.Config().trackDeadzone, 0.02f),
			"live centroid tracking smoothly lowers pivot to kneeling height");
	}

	// 8. User framing preserved across Pose Lab node transitions; distant cast triggers reframe.
	{
		OrbitCamera cam;
		OrbitEnterSeed standing = MakeStandingPairSeed();
		cam.Enter(standing);
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		// User orbits and zooms to a custom framing.
		OrbitInput steer;
		steer.mouseDx = 250.0f;
		steer.mouseDy = -80.0f;
		steer.mouseWheel = 4.0f;
		(void)cam.Step(1.0f / 60.0f, steer);
		for (int i = 0; i < 60; ++i) (void)cam.Step(1.0f / 60.0f, {});

		const float userAz = cam.Azimuth();
		const float userEl = cam.Elevation();
		const float userRad = cam.Radius();

		// Switch to kneeling node at the same spot.
		OrbitEnterSeed kneeling = standing;
		kneeling.alreadyActive = true;
		kneeling.castCentroid.z = 0.70f;
		cam.Enter(kneeling);
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		Check(Near(cam.Azimuth(), userAz, 0.01f) &&
			  Near(cam.Elevation(), userEl, 0.01f) &&
			  Near(cam.Radius(), userRad, 0.02f),
			"same-spot pose transition preserves user-chosen orbit angle and zoom");
		Check(Near(cam.TrackedPivot().z, 0.70f, 0.02f),
			"same-spot pose transition still smoothly glides pivot height to kneeling");

		// Retargeting a distant cast (> 1.5 m away) reframes and clears pan.
		OrbitEnterSeed distant = standing;
		distant.alreadyActive = true;
		distant.castCentroid = { 18.0f, 20.0f, 1.15f };
		cam.Enter(distant);
		Check(cam.IsReframing() && !cam.UserSteered(),
			"distant cast retarget engages reframe swoop");
	}

	// 9. Hold-RMB screen-space framing: shifts in camera (right, up) plane without orbiting,
	//    scales with radius, softly clamps to maxPanRadius, and recenters cleanly.
	{
		OrbitCamera cam;
		cam.Enter(MakeStandingPairSeed());
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		const float azBefore = cam.Azimuth();
		const float elBefore = cam.Elevation();
		const Vec3  fwd = OrbitLookDirection(azBefore, -elBefore);

		// Drag mouse right (+dx) and up (-dy) while holding RMB.
		OrbitInput rmbDrag;
		rmbDrag.mousePanHeld = true;
		rmbDrag.mouseDx = 80.0f;
		rmbDrag.mouseDy = -60.0f;
		(void)cam.Step(1.0f / 60.0f, rmbDrag);
		for (int i = 0; i < 60; ++i) (void)cam.Step(1.0f / 60.0f, {});

		Check(Near(cam.Azimuth(), azBefore, 1e-4f) && Near(cam.Elevation(), elBefore, 1e-4f),
			"Hold-RMB drag does not orbit azimuth or elevation");
		const Vec3 pan = cam.PanOffset();
		Check(Dist(pan, {}) > 0.15f && pan.z > 0.05f,
			"Hold-RMB drag shifts framing in screen-right and screen-up directions");
		const float alongFwd = pan.x * fwd.x + pan.y * fwd.y + pan.z * fwd.z;
		Check(std::abs(alongFwd) < 0.02f,
			"Hold-RMB screen-space pan has zero forward/back drift along the camera ray");

		// Excessive dragging clamps smoothly inside maxPanRadius leash.
		for (int i = 0; i < 120; ++i) {
			OrbitInput hardDrag;
			hardDrag.mousePanHeld = true;
			hardDrag.mouseDx = 200.0f;
			hardDrag.mouseDy = -100.0f;
			(void)cam.Step(1.0f / 60.0f, hardDrag);
		}
		Check(Dist(cam.PanOffset(), {}) <= cam.Config().maxPanRadius + 0.02f,
			"Hold-RMB framing offset stays clamped within maxPanRadius leash");

		// Recenter clears framing offset smoothly back to zero.
		OrbitInput recenter;
		recenter.recenterFraming = true;
		(void)cam.Step(1.0f / 60.0f, recenter);
		for (int i = 0; i < 60; ++i) (void)cam.Step(1.0f / 60.0f, {});
		Check(Dist(cam.PanOffset(), {}) < 0.02f, "recenter smoothly returns framing offset to zero");
	}

	// 10. Smooth floor grazing: never penetrates floorZ, compresses radius cleanly, never collapses onto pivot.
	{
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		cam.Enter(seed);
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		// Tilt far downward below horizontal (negative elevation -> camera below pivot looking up).
		OrbitInput lookUp;
		lookUp.mouseDy = -35.0f;
		float prevPitch = cam.Step(1.0f / 60.0f, {}).pitch;
		for (int i = 0; i < 40; ++i) {
			const OrbitPose pose = cam.Step(1.0f / 60.0f, lookUp);
			Check(pose.position.z >= cam.FloorZ() - 1e-4f, "camera position never penetrates floor plane");
			Check(pose.effectiveRadius >= cam.Config().minFloorRadius - 1e-3f,
				"floor grazing never collapses camera onto pivot");
			Check(std::abs(pose.pitch - prevPitch) < 0.25f, "pitch remains continuous during floor grazing");
			prevPitch = pose.pitch;
		}
		const OrbitPose lowPose = cam.Step(1.0f / 60.0f, {});
		Check(lowPose.effectiveRadius < cam.Radius() - 0.1f,
			"tilting low smoothly compresses effective radius to graze above the floor");
	}

	// 11. High-frequency mouse micro-tremor is strongly attenuated while slow drag preserves 100% total angle,
	//     and stopping abruptly after a fast sweep produces zero overshoot.
	{
		OrbitCamera cam;
		cam.Enter(MakeStandingPairSeed());
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		// Zero-mean 15 Hz micro-tremor: raw target swings +/-2 counts (peak-to-peak 4 counts)
		// around baseAz - 2*sens. Measure steady-state AC peak-to-peak ripple vs raw peak-to-peak.
		const float rawPeakToPeak = 4.0f * cam.Config().baseYawSens;
		float       minAz = 1e9f;
		float       maxAz = -1e9f;
		for (int i = 0; i < 60; ++i) {
			OrbitInput tremor;
			tremor.mouseDx = ((i / 2) % 2 == 0) ? 2.0f : -2.0f;
			(void)cam.Step(1.0f / 60.0f, tremor);
			if (i >= 20) {
				minAz = std::min(minAz, cam.Azimuth());
				maxAz = std::max(maxAz, cam.Azimuth());
			}
		}
		Check((maxAz - minAz) < rawPeakToPeak * 0.20f,
			"adaptive input filter + critically damped spring attenuates >80% of 15 Hz hand micro-tremor");

		// Fast sweep then abrupt stop: must converge to exact target with zero overshoot.
		OrbitCamera sweepCam;
		sweepCam.Enter(MakeStandingPairSeed());
		for (int i = 0; i < 150; ++i) (void)sweepCam.Step(1.0f / 60.0f, {});
		const float startAz = sweepCam.Azimuth();
		for (int i = 0; i < 20; ++i) {
			OrbitInput fast;
			fast.mouseDx = -35.0f;  // increases azimuth rapidly
			(void)sweepCam.Step(1.0f / 60.0f, fast);
		}
		const float finalTarget = sweepCam.TargetAzimuth();
		Check(finalTarget > startAz + 1.0f, "fast sweep covers a wide arc");
		for (int i = 0; i < 90; ++i) {
			(void)sweepCam.Step(1.0f / 60.0f, {});
			Check(sweepCam.Azimuth() <= finalTarget + 1e-4f,
				"abrupt stop after fast sweep never overshoots target azimuth");
		}
		Check(Near(sweepCam.Azimuth(), finalTarget, 1e-3f),
			"camera settles cleanly to 100% of accumulated mouse motion");
	}

	// 12. Bone-locked W/S height shift: glides hips <-> face (standing and lying) and resets on recenter.
	{
		OrbitCamera cam;
		OrbitActorAnchor actorA{ 0x14u, { 10.0f, 20.0f, 0.90f }, { 10.0f, 20.0f, 1.65f }, 0.0f };
		OrbitEnterSeed seed = MakeStandingPairSeed();
		seed.actors[0] = actorA;
		seed.actorCount = 1;
		seed.castCentroid = { 10.0f, 20.0f, 0.90f * 0.65f + 1.65f * 0.35f };
		cam.Enter(seed);
		for (int i = 0; i < 180; ++i) (void)cam.Step(1.0f / 60.0f, {});

		// Hold W to glide up to face (t = 1.0).
		for (int i = 0; i < 90; ++i) {
			OrbitInput up;
			up.focusHeightDelta = 1.0f;
			up.actors[0] = actorA;
			up.actorCount = 1;
			(void)cam.Step(1.0f / 60.0f, up);
		}
		Check(Near(cam.FocusBodyT(), 1.0f, 1e-3f), "holding W reaches head focus (t = 1.0)");
		Check(Dist(cam.TrackedPivot(), actorA.head) < 0.02f, "W glides tracked pivot directly to head bone");

		// Hold S to glide down to hips (t = 0.0).
		for (int i = 0; i < 120; ++i) {
			OrbitInput down;
			down.focusHeightDelta = -1.0f;
			down.actors[0] = actorA;
			down.actorCount = 1;
			(void)cam.Step(1.0f / 60.0f, down);
		}
		Check(Near(cam.FocusBodyT(), 0.0f, 1e-3f), "holding S reaches hips focus (t = 0.0)");
		Check(Dist(cam.TrackedPivot(), actorA.hips) < 0.02f, "S glides tracked pivot directly to hips bone");

		// Lying pose: head is offset horizontally from hips; W still glides along spine to head.
		OrbitActorAnchor lyingA{ 0x14u, { 10.0f, 20.0f, 0.45f }, { 10.0f, 20.75f, 0.48f }, 0.0f };
		for (int i = 0; i < 120; ++i) {
			OrbitInput upLying;
			upLying.focusHeightDelta = 1.0f;
			upLying.actors[0] = lyingA;
			upLying.actorCount = 1;
			(void)cam.Step(1.0f / 60.0f, upLying);
		}
		Check(Dist(cam.TrackedPivot(), lyingA.head) < 0.02f,
			"W glides cleanly along horizontal spine to head bone in lying poses");

		// Recenter restores default torso height (0.35).
		OrbitInput reset;
		reset.recenterFraming = true;
		reset.actors[0] = actorA;
		reset.actorCount = 1;
		(void)cam.Step(1.0f / 60.0f, reset);
		Check(Near(cam.FocusBodyT(), cam.Config().defaultFocusBodyT, 1e-4f),
			"recenter restores default torso height");
	}

	// 13. Screen-relative A/D actor focus: Left <-> Center <-> Right, respects 180-deg orbit,
	//     clears stale RMB offset on actor switch, and preserves lock across same-spot transitions.
	{
		OrbitCamera cam;
		// Two actors separated along Y: A at y=19.4, B at y=20.6.
		// Side-on view settles at azimuth ~ +pi/2 (looking -X; camRight = (0, +1, 0) -> A is screen-left, B is screen-right).
		OrbitActorAnchor actorA{ 0x101u, { 10.0f, 19.4f, 0.90f }, { 10.0f, 19.4f, 1.60f }, 0.0f };
		OrbitActorAnchor actorB{ 0x202u, { 10.0f, 20.6f, 0.90f }, { 10.0f, 20.6f, 1.60f }, 0.0f };
		OrbitEnterSeed seed = MakeStandingPairSeed();
		seed.fallbackHeading = 0.5f * kPi;
		seed.actors[0] = actorA;
		seed.actors[1] = actorB;
		seed.actorCount = 2;
		cam.Enter(seed);
		for (int i = 0; i < 180; ++i) (void)cam.Step(1.0f / 60.0f, {});
		Check(cam.FocusActorId() == 0, "fresh orbit starts focused on cast center");

		// Add a screen-space RMB pan offset first to verify A/D clears it cleanly.
		{
			OrbitInput drag;
			drag.mousePanHeld = true;
			drag.mouseDx = 120.0f;
			drag.actors[0] = actorA;
			drag.actors[1] = actorB;
			drag.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, drag);
			for (int i = 0; i < 40; ++i) (void)cam.Step(1.0f / 60.0f, {});
			Check(Dist(cam.PanOffset(), {}) > 0.1f, "RMB pan offset established before actor focus switch");
		}

		// Tap A (-1): focuses screen-left actor (actorA at y=19.4) and clears RMB offset.
		{
			OrbitInput tapA;
			tapA.actorFocusStep = -1;
			tapA.actors[0] = actorA;
			tapA.actors[1] = actorB;
			tapA.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, tapA);
			for (int i = 0; i < 90; ++i) {
				OrbitInput hold;
				hold.actors[0] = actorA;
				hold.actors[1] = actorB;
				hold.actorCount = 2;
				(void)cam.Step(1.0f / 60.0f, hold);
			}
			Check(cam.FocusActorId() == actorA.id, "tapping A focuses screen-left actor");
			Check(Near(cam.TrackedPivot().y, 19.4f, 0.02f), "pivot glides onto screen-left actor");
			Check(Dist(cam.PanOffset(), {}) < 0.02f, "switching actor clears stale RMB framing offset");
		}

		// Tap D (+1): returns to Center; tap D again: focuses screen-right actor (actorB at y=20.6).
		{
			OrbitInput tapD;
			tapD.actorFocusStep = 1;
			tapD.actors[0] = actorA;
			tapD.actors[1] = actorB;
			tapD.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, tapD);
			Check(cam.FocusActorId() == 0, "tapping D from left actor returns to cast center");
			(void)cam.Step(1.0f / 60.0f, tapD);
			Check(cam.FocusActorId() == actorB.id, "tapping D from center focuses screen-right actor");
		}

		// Same-spot pose transition preserves focused actor lock.
		{
			OrbitEnterSeed nextNode = seed;
			nextNode.alreadyActive = true;
			cam.Enter(nextNode);
			Check(cam.FocusActorId() == actorB.id, "same-spot pose transition preserves locked actor focus");
		}

		// Orbit 180 degrees around so actorB (y=20.6) is now on the SCREEN-LEFT (camRight = (0, -1, 0)).
		// Actor lock stays on actorB while orbiting; tapping D (screen-right) now steps back to Center!
		{
			const float countsForPi = kPi / cam.Config().baseYawSens;
			OrbitInput flip;
			flip.mouseDx = countsForPi;
			flip.actors[0] = actorA;
			flip.actors[1] = actorB;
			flip.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, flip);
			for (int i = 0; i < 120; ++i) {
				OrbitInput settle;
				settle.actors[0] = actorA;
				settle.actors[1] = actorB;
				settle.actorCount = 2;
				(void)cam.Step(1.0f / 60.0f, settle);
			}
			Check(cam.FocusActorId() == actorB.id, "orbiting 180 deg preserves actor lock");

			OrbitInput tapRight;
			tapRight.actorFocusStep = 1;
			tapRight.actors[0] = actorA;
			tapRight.actors[1] = actorB;
			tapRight.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, tapRight);
			Check(cam.FocusActorId() == 0,
				"after 180 deg orbit, tapping D steps right from actorB back to cast center");
		}

		// Recenter returns focus to cast center even if locked on an actor.
		{
			OrbitInput tapA;
			tapA.actorFocusStep = -1;
			tapA.actors[0] = actorA;
			tapA.actors[1] = actorB;
			tapA.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, tapA);
			Check(cam.FocusActorId() != 0, "actor focus engaged");

			OrbitInput recenter;
			recenter.recenterFraming = true;
			recenter.actors[0] = actorA;
			recenter.actors[1] = actorB;
			recenter.actorCount = 2;
			(void)cam.Step(1.0f / 60.0f, recenter);
			Check(cam.FocusActorId() == 0, "recenter resets actor focus back to cast center");
		}
	}

	// 14. Wall & ceiling collision: fast pull-in on wall contact, gentle pop-back once clear,
	//     smart zoom-in while wall-clamped, minCollisionRadius floor, and RMB pan wall clamp.
	{
		// Synthetic room: solid wall at x = 11.2 (blocks +X side of pivot x=10 at ~1.0 m clearance)
		// and low ceiling at z = 2.5 (clear at default 16 deg elevation, blocks high overhead views).
		struct RoomBox
		{
			float maxX{ 11.2f };
			float maxZ{ 2.5f };
			bool  wallEnabled{ true };
		};
		auto probeRoom = [](const Vec3& a_pivot, const Vec3& a_desired, float a_sphereR, void* a_ctx) -> float {
			const auto* room = static_cast<const RoomBox*>(a_ctx);
			const float dx = a_desired.x - a_pivot.x;
			const float dy = a_desired.y - a_pivot.y;
			const float dz = a_desired.z - a_pivot.z;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (dist <= 1e-4f) return dist;
			float minT = 1.0f;
			if (room->wallEnabled && dx > 1e-4f) {
				const float limitX = room->maxX - a_sphereR;
				const float t = (limitX - a_pivot.x) / dx;
				if (t < minT) minT = std::max(0.0f, t);
			}
			if (dz > 1e-4f) {
				const float limitZ = room->maxZ - a_sphereR;
				const float t = (limitZ - a_pivot.z) / dz;
				if (t < minT) minT = std::max(0.0f, t);
			}
			return dist * minT;
		};

		RoomBox room;
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		// Put camera on +X side looking -X (azimuth = +pi/2) with no probe on enter so we test runtime pull-in.
		seed.fallbackHeading = 0.5f * kPi;
		cam.Enter(seed);
		for (int i = 0; i < 180; ++i) (void)cam.Step(1.0f / 60.0f, {});
		const float desiredUserRadius = cam.Radius();
		Check(desiredUserRadius > 2.5f, "unobstructed orbit sits at full desired radius");

		// Now engage room probe: wall at x=11.2 blocks the camera on +X side (~1.02 m from x=10).
		OrbitPose hitPose{};
		for (int i = 0; i < 6; ++i) {  // 100 ms
			hitPose = cam.Step(1.0f / 60.0f, {}, probeRoom, &room);
		}
		Check(cam.IsWallClamped(), "camera detects wall obstruction");
		Check(hitPose.position.x <= room.maxX - cam.Config().collisionSphereRadius + 0.08f,
			"fast pull-in keeps camera safely in front of wall within 100 ms");
		Check(Near(cam.Radius(), desiredUserRadius, 1e-3f),
			"wall pull-in preserves user's underlying desired zoom radius");

		// Smart zoom-in while wall-clamped: a single scroll notch IN immediately lowers targetRadius below wall distance.
		const float clampedR = cam.CollisionRadius();
		OrbitInput zoomIn;
		zoomIn.mouseWheel = 1.0f;
		(void)cam.Step(1.0f / 60.0f, zoomIn, probeRoom, &room);
		Check(cam.TargetRadius() < clampedR,
			"scrolling zoom-in while wall-clamped responds on the first notch");

		// Reset to wide radius, hit wall again, then remove wall and verify gentle pop-back (slower than pull-in).
		OrbitCamera popCam;
		popCam.Enter(seed);
		for (int i = 0; i < 180; ++i) (void)popCam.Step(1.0f / 60.0f, {});
		for (int i = 0; i < 10; ++i) (void)popCam.Step(1.0f / 60.0f, {}, probeRoom, &room);
		const float pulledR = popCam.CollisionRadius();
		Check(pulledR < 1.25f, "camera pulled in cleanly against wall");

		room.wallEnabled = false;
		// After 6 frames (100 ms) of clear space, gentle pop-back should still be gliding smoothly (not snapped).
		for (int i = 0; i < 6; ++i) (void)popCam.Step(1.0f / 60.0f, {}, probeRoom, &room);
		const float midPopR = popCam.CollisionRadius();
		Check(midPopR > pulledR + 0.05f && midPopR < desiredUserRadius - 0.35f,
			"pop-back glides out gently rather than snapping back in 100 ms");
		for (int i = 0; i < 180; ++i) (void)popCam.Step(1.0f / 60.0f, {}, probeRoom, &room);
		Check(Near(popCam.CollisionRadius(), desiredUserRadius, 0.01f) && !popCam.IsWallClamped(),
			"pop-back settles smoothly back to exact user zoom radius with zero overshoot");

		// Low ceiling collision when orbiting high above the cast.
		OrbitInput lookHigh;
		lookHigh.mouseDy = 450.0f;  // tilt high above looking down
		(void)popCam.Step(1.0f / 60.0f, lookHigh, probeRoom, &room);
		OrbitPose ceilPose{};
		for (int i = 0; i < 90; ++i) ceilPose = popCam.Step(1.0f / 60.0f, {}, probeRoom, &room);
		Check(ceilPose.position.z <= room.maxZ - popCam.Config().collisionSphereRadius + 0.05f,
			"ceiling collision pulls camera down below low ceiling");

		// Tight wall hit never crushes below minCollisionRadius.
		auto veryCloseWall = [](const Vec3&, const Vec3&, float, void*) -> float { return 0.10f; };
		OrbitPose tightPose{};
		for (int i = 0; i < 30; ++i) tightPose = popCam.Step(1.0f / 60.0f, {}, veryCloseWall, nullptr);
		Check(tightPose.effectiveRadius >= popCam.Config().minCollisionRadius - 0.01f,
			"tight wall hit respects minCollisionRadius floor and never crushes into actors");

		// Hold-RMB framing offset clamps pivot against nearby wall instead of pushing pivot behind wall.
		room.wallEnabled = true;
		room.maxX = 10.45f;
		OrbitCamera panCam;
		OrbitEnterSeed frontSeed = MakeStandingPairSeed();
		frontSeed.fallbackHeading = 0.0f;  // looking +Y, so camRight = +X (directly toward wall at 10.45)
		panCam.Enter(frontSeed);
		for (int i = 0; i < 120; ++i) (void)panCam.Step(1.0f / 60.0f, {});
		// Orbit to azimuth = 0 (looking +Y, camRight = +X).
		OrbitInput alignY;
		alignY.mouseDx = (panCam.Azimuth()) / panCam.Config().baseYawSens;
		(void)panCam.Step(1.0f / 60.0f, alignY);
		for (int i = 0; i < 90; ++i) (void)panCam.Step(1.0f / 60.0f, {});
		OrbitPose panPose{};
		for (int i = 0; i < 40; ++i) {
			OrbitInput dragRight;
			dragRight.mousePanHeld = true;
			dragRight.mouseDx = 80.0f;
			panPose = panCam.Step(1.0f / 60.0f, dragRight, probeRoom, &room);
		}
		Check(panPose.pivot.x <= room.maxX + 0.02f,
			"Hold-RMB screen-space framing stops pivot at walls instead of sliding through them");
	}

	// 15. Smart entry side selection: automatically chooses open side when near side hits a wall,
	//     and checks corridor axis ends when both sides are cramped.
	{
		// Wall on +X side (blocks side1 at az = +pi/2 where camPos.x > pivot.x); -X side (az = -pi/2) is wide open.
		auto wallOnPosX = [](const Vec3& a_pivot, const Vec3& a_desired, float a_r, void*) -> float {
			const float dx = a_desired.x - a_pivot.x;
			const float dy = a_desired.y - a_pivot.y;
			const float dz = a_desired.z - a_pivot.z;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (dx > 0.1f) {
				const float t = std::max(0.0f, (a_pivot.x + 0.75f - a_r - a_pivot.x) / dx);
				return std::min(dist, dist * t);
			}
			return dist;
		};

		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		// Player approaches slightly biased toward +pi/2 (blocked +X side).
		seed.fallbackHeading = 0.4f * kPi;
		cam.Enter(seed, wallOnPosX, nullptr);
		for (int i = 0; i < 180; ++i) (void)cam.Step(1.0f / 60.0f, {}, wallOnPosX, nullptr);
		Check(Near(cam.Azimuth(), -0.5f * kPi, 0.05f),
			"smart entry side switches from blocked +X side to open -X side");

		// Narrow hallway: walls on BOTH +X and -X sides (0.75 m each), while +/-Y corridor ends are open!
		auto narrowHall = [](const Vec3& a_pivot, const Vec3& a_desired, float a_r, void*) -> float {
			const float dx = a_desired.x - a_pivot.x;
			const float dy = a_desired.y - a_pivot.y;
			const float dz = a_desired.z - a_pivot.z;
			const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (std::abs(dx) > 0.1f) {
				const float t = std::max(0.0f, (0.75f - a_r) / std::abs(dx));
				return std::min(dist, dist * t);
			}
			return dist;
		};
		OrbitCamera hallCam;
		hallCam.Enter(seed, narrowHall, nullptr);
		for (int i = 0; i < 180; ++i) (void)hallCam.Step(1.0f / 60.0f, {}, narrowHall, nullptr);
		// Corridor ends along Y axis correspond to azimuth ~ 0 or ~ pi (|sin(az)| ~ 0).
		Check(std::abs(std::sin(hallCam.Azimuth())) < 0.08f,
			"smart entry falls back to clear corridor axis when both side-on views are blocked by walls");
	}

	// 16. OrbitToStarfieldAngles: CCW->CW yaw conversion into [0, 2pi) matches horizontal look vector,
	//     flips pitch sign (+up -> +down), clamps steep pitch, and sanitizes non-finite inputs.
	{
		constexpr float kTwoPi = 2.0f * kPi;
		const std::array<float, 7> testYaws{
			0.0f, 0.5f * kPi, -0.5f * kPi, kPi, -0.75f * kPi, 2.35f, 5.0f * kPi + 0.3f
		};
		for (const float oy : testYaws) {
			float sfYaw = -1.0f;
			float sfPitch = 0.0f;
			OrbitToStarfieldAngles(oy, 0.0f, sfYaw, sfPitch);
			Check(sfYaw >= 0.0f && sfYaw < kTwoPi, "Starfield yaw wrapped strictly into [0, 2pi)");
			const Vec3 orbitFwd = OrbitLookDirection(oy, 0.0f);
			const float sfFwdX = std::sin(sfYaw);
			const float sfFwdY = std::cos(sfYaw);
			Check(Near(sfFwdX, orbitFwd.x, 1e-5f) && Near(sfFwdY, orbitFwd.y, 1e-5f),
				"Starfield CW yaw reproduces exact OrbitLookDirection horizontal forward");
		}

		float sfYaw = 0.0f, sfPitch = 0.0f;
		OrbitToStarfieldAngles(0.0f, 0.5f, sfYaw, sfPitch);
		Check(Near(sfPitch, -0.5f, 1e-5f), "positive orbit pitch (looking up) maps to negative Starfield pitch");

		OrbitToStarfieldAngles(0.0f, -0.6f, sfYaw, sfPitch);
		Check(Near(sfPitch, 0.6f, 1e-5f), "negative orbit pitch (looking down) maps to positive Starfield pitch");

		OrbitToStarfieldAngles(0.0f, 1.45f, sfYaw, sfPitch);
		Check(Near(sfPitch, -1.25f, 1e-5f), "steep upward orbit pitch clamps cleanly to -1.25 rad");

		OrbitToStarfieldAngles(0.0f, -1.45f, sfYaw, sfPitch);
		Check(Near(sfPitch, 1.25f, 1e-5f), "steep downward orbit pitch clamps cleanly to +1.25 rad");

		const float nanVal = std::numeric_limits<float>::quiet_NaN();
		OrbitToStarfieldAngles(nanVal, nanVal, sfYaw, sfPitch);
		Check(Near(sfYaw, 0.0f, 1e-5f) && Near(sfPitch, 0.0f, 1e-5f),
			"non-finite orbit angles sanitize safely to zero");
	}

	// 17. OrbitExitGlide: Hermite smoothstep ease-in/out, shortest-arc SLERP across antipodal quats,
	//     live moving target tracking, and Cancel().
	{
		OrbitExitGlide glide;
		const Vec3  p0{ 10.0f, 20.0f, 3.0f };
		const Vec3  p1{ 12.0f, 24.0f, 1.6f };
		const Quat4 q0{ 1.0f, 0.0f, 0.0f, 0.0f };
		// Negated representation of a small +0.4 rad Z rotation (dot < 0 -> must take shortest arc, not 337 deg!).
		const float halfAngle = 0.2f;
		const Quat4 q1Antipodal{ -std::cos(halfAngle), 0.0f, 0.0f, -std::sin(halfAngle) };

		glide.Start(p0, q0, 0.30f);
		Check(glide.active, "glide becomes active on Start");

		Vec3 outPos{};
		Quat4 outQuat{};
		bool done = glide.Step(0.0f, p1, q1Antipodal, outPos, outQuat);
		Check(!done && Near(outPos.x, p0.x, 1e-5f) && Near(outPos.y, p0.y, 1e-5f) && Near(outPos.z, p0.z, 1e-5f),
			"t=0 returns exact start position");

		// Step to u = 0.1 (0.03 s): Hermite smoothstep s = 0.01 * (3 - 0.2) = 0.028 (slow ease-in).
		done = glide.Step(0.03f, p1, q1Antipodal, outPos, outQuat);
		const float fracEarly = (outPos.x - p0.x) / (p1.x - p0.x);
		Check(!done && fracEarly > 0.02f && fracEarly < 0.04f,
			"Hermite smoothstep eases gently out of rest (u=0.1 -> s=0.028)");

		// Step to u = 0.5 (total 0.15 s in sub-100ms steps): exact midpoint + shortest-arc quaternion (~0.1 rad, NOT ~pi rad!).
		(void)glide.Step(0.06f, p1, q1Antipodal, outPos, outQuat);
		done = glide.Step(0.06f, p1, q1Antipodal, outPos, outQuat);
		const float qLen = std::sqrt(
			outQuat.w * outQuat.w + outQuat.x * outQuat.x + outQuat.y * outQuat.y + outQuat.z * outQuat.z);
		Check(!done && Near(outPos.x, 11.0f, 1e-4f) && Near(outPos.y, 22.0f, 1e-4f) && Near(qLen, 1.0f, 1e-4f),
			"u=0.5 hits exact midpoint with unit quaternion");
		Check(std::abs(outQuat.w) > 0.99f && Near(std::abs(outQuat.z), std::sin(0.1f), 1e-3f),
			"shortest-arc SLERP crosses antipodal quaternions directly instead of spinning the long way");

		// Move target live during second half and verify completion lands on the new live target.
		const Vec3 p1Moved{ 13.5f, 25.0f, 1.75f };
		(void)glide.Step(0.05f, p1Moved, q1Antipodal, outPos, outQuat);
		(void)glide.Step(0.05f, p1Moved, q1Antipodal, outPos, outQuat);
		done = glide.Step(0.06f, p1Moved, q1Antipodal, outPos, outQuat);
		Check(done && !glide.active, "glide completes cleanly at t >= duration");
		Check(Near(outPos.x, p1Moved.x, 1e-4f) && Near(outPos.y, p1Moved.y, 1e-4f) && Near(outPos.z, p1Moved.z, 1e-4f),
			"completed glide lands accurately on a moving live target");

		// Cancel immediately stops an in-flight glide.
		glide.Start(p0, q0, 0.30f);
		glide.Cancel();
		Check(!glide.active, "Cancel immediately deactivates glide");
	}

	// 18. ResumeFromLivePose (MMB free-fly return): frame 0 matches live free-fly pose even with
	//     non-zero framing offset / actor lock, then glides smoothly back to the retained orbit shot.
	{
		OrbitCamera cam;
		OrbitEnterSeed seed = MakeStandingPairSeed();
		OrbitActorAnchor actorA{ 0x14u, { 10.0f, 19.4f, 0.9f }, { 10.0f, 19.4f, 1.6f }, 0.0f };
		OrbitActorAnchor actorB{ 0x20u, { 10.0f, 20.6f, 0.9f }, { 10.0f, 20.6f, 1.6f }, 0.0f };
		seed.actors[0] = actorA;
		seed.actors[1] = actorB;
		seed.actorCount = 2;
		cam.Enter(seed);

		// Establish a customized user shot: lock actorB, raise focus height, zoom closer, and Hold-RMB pan.
		OrbitInput customize;
		customize.actors[0] = actorA;
		customize.actors[1] = actorB;
		customize.actorCount = 2;
		customize.actorFocusStep = 1;
		customize.mouseWheel = 2.0f;
		(void)cam.Step(1.0f / 60.0f, customize);

		for (int i = 0; i < 20; ++i) {
			OrbitInput panAndLift;
			panAndLift.actors[0] = actorA;
			panAndLift.actors[1] = actorB;
			panAndLift.actorCount = 2;
			panAndLift.focusHeightDelta = 1.0f;
			panAndLift.mousePanHeld = true;
			panAndLift.mouseDx = 15.0f;
			panAndLift.mouseDy = -10.0f;
			(void)cam.Step(1.0f / 60.0f, panAndLift);
		}
		OrbitPose retained{};
		for (int i = 0; i < 180; ++i) {
			OrbitInput settle;
			settle.actors[0] = actorA;
			settle.actors[1] = actorB;
			settle.actorCount = 2;
			retained = cam.Step(1.0f / 60.0f, settle);
		}
		const std::uint32_t retainedActor = cam.FocusActorId();
		const float         retainedHeight = cam.FocusBodyT();
		const float         retainedRadius = cam.Radius();
		const Vec3          retainedPan = cam.PanOffset();
		Check(retainedActor == actorB.id && retainedHeight > 0.65f &&
			(std::abs(retainedPan.x) > 0.05f || std::abs(retainedPan.y) > 0.05f || std::abs(retainedPan.z) > 0.05f),
			"customized orbit shot established before MMB free-fly");

		// Simulate flying away in MMB free-fly to a completely different vantage point and orientation.
		const Vec3  freeFlyPos{ 4.5f, 14.0f, 3.2f };
		const Vec3  freeFlyFwd = OrbitLookDirection(-0.85f, -0.35f);
		cam.ResumeFromLivePose(freeFlyPos, freeFlyFwd);
		Check(cam.IsReframing(), "ResumeFromLivePose arms smooth reframe swoop");

		// Frame 0 must match the live free-fly camera position and look direction with zero snap.
		const OrbitPose p0 = cam.Step(0.0f, {});
		Check(Dist(p0.position, freeFlyPos) < 1e-4f,
			"MMB-OFF frame 0 matches live free-fly position even with retained pan offset");
		Check(Near(p0.forward.x, freeFlyFwd.x, 1e-4f) &&
			Near(p0.forward.y, freeFlyFwd.y, 1e-4f) &&
			Near(p0.forward.z, freeFlyFwd.z, 1e-4f),
			"MMB-OFF frame 0 matches live free-fly look direction");

		// Step smoothly to settle: must return right back to the retained orbit framing & actor lock.
		OrbitPose returned{};
		for (int i = 0; i < 240; ++i) {
			OrbitInput idle;
			idle.actors[0] = actorA;
			idle.actors[1] = actorB;
			idle.actorCount = 2;
			returned = cam.Step(1.0f / 60.0f, idle);
		}
		Check(Dist(returned.position, retained.position) < 0.02f,
			"MMB-OFF swoop settles back onto the exact retained orbit position");
		Check(Near(cam.Radius(), retainedRadius, 0.01f) &&
			cam.FocusActorId() == retainedActor &&
			Near(cam.FocusBodyT(), retainedHeight, 1e-3f),
			"MMB-OFF swoop preserves retained zoom radius, locked actor, and body height");

		// Degenerate inputs (zero-length forward / NaN) must be safely ignored.
		const Vec3 beforeBad = returned.position;
		cam.ResumeFromLivePose(freeFlyPos, { 0.0f, 0.0f, 0.0f });
		cam.ResumeFromLivePose({ std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f }, freeFlyFwd);
		const OrbitPose afterBad = cam.Step(0.0f, {});
		Check(Dist(afterBad.position, beforeBad) < 1e-4f,
			"ResumeFromLivePose ignores degenerate/non-finite live camera inputs");
	}

	// 19. ApplyUserSettings: sensitivity scales mouse & stick steering, smoothing presets tune spring
	//     damping, and extreme/NaN values clamp safely.
	{
		OrbitCamera cam;
		OrbitUserSettings settings;
		settings.smoothing = OrbitSmoothingPreset::kSnappy;
		settings.sensitivity = 2.0f;
		cam.ApplyUserSettings(settings);
		const float snappyTau = cam.Config().angleSmoothTime;

		settings.smoothing = OrbitSmoothingPreset::kCinematic;
		cam.ApplyUserSettings(settings);
		const float cinematicTau = cam.Config().angleSmoothTime;

		settings.smoothing = OrbitSmoothingPreset::kSilky;
		cam.ApplyUserSettings(settings);
		const float silkyTau = cam.Config().angleSmoothTime;

		Check(snappyTau < cinematicTau && cinematicTau < silkyTau,
			"smoothing presets order spring time constants strictly: Snappy < Cinematic < Silky");

		OrbitEnterSeed solo;
		solo.castCentroid = { 0.0f, 0.0f, 1.0f };
		solo.castFloorZ = 0.0f;
		solo.castSpread = 0.0f;

		// Sensitivity scales mouse and right-stick deltas proportionally (2.0x vs 1.0x).
		OrbitCamera cam1x, cam2x;
		OrbitUserSettings s1x, s2x;
		s1x.sensitivity = 1.0f;
		s2x.sensitivity = 2.0f;
		cam1x.ApplyUserSettings(s1x);
		cam2x.ApplyUserSettings(s2x);
		cam1x.Enter(solo);
		cam2x.Enter(solo);
		for (int i = 0; i < 120; ++i) {
			(void)cam1x.Step(1.0f / 60.0f, {});
			(void)cam2x.Step(1.0f / 60.0f, {});
		}
		const float azBefore1 = cam1x.TargetAzimuth();
		const float azBefore2 = cam2x.TargetAzimuth();
		OrbitInput drag;
		drag.mouseDx = 40.0f;
		(void)cam1x.Step(1.0f / 60.0f, drag);
		(void)cam2x.Step(1.0f / 60.0f, drag);
		const float dAz1 = std::abs(cam1x.TargetAzimuth() - azBefore1);
		const float dAz2 = std::abs(cam2x.TargetAzimuth() - azBefore2);
		Check(dAz1 > 0.01f && Near(dAz2, dAz1 * 2.0f, 1e-4f),
			"userSensitivity scales mouse orbit deltas linearly");

		const float stickBefore1 = cam1x.TargetAzimuth();
		const float stickBefore2 = cam2x.TargetAzimuth();
		OrbitInput stick;
		stick.padRightX = 0.8f;
		(void)cam1x.Step(1.0f / 60.0f, stick);
		(void)cam2x.Step(1.0f / 60.0f, stick);
		const float sAz1 = std::abs(cam1x.TargetAzimuth() - stickBefore1);
		const float sAz2 = std::abs(cam2x.TargetAzimuth() - stickBefore2);
		Check(sAz1 > 0.005f && Near(sAz2, sAz1 * 2.0f, 1e-4f),
			"userSensitivity scales right-stick orbit deltas linearly");

		// Out-of-range and NaN values clamp safely without corrupting config.
		OrbitUserSettings extreme;
		extreme.sensitivity = 99.0f;
		cam1x.ApplyUserSettings(extreme);
		Check(Near(cam1x.Config().userSensitivity, 3.0f, 1e-4f),
			"ApplyUserSettings clamps extreme sensitivity");

		OrbitUserSettings nanSettings;
		nanSettings.sensitivity = std::numeric_limits<float>::quiet_NaN();
		cam1x.ApplyUserSettings(nanSettings);
		Check(std::isfinite(cam1x.Config().userSensitivity),
			"ApplyUserSettings ignores NaN fields safely");
	}

	// 20. OrbitDirectionToAngles: round-trips OrbitLookDirection, normalizes non-unit inputs,
	//     preserves fallback yaw at vertical poles, and rejects zero/NaN vectors.
	{
		const std::array<std::pair<float, float>, 5> cases{ {
			{ 0.0f, 0.0f },
			{ 0.75f, 0.42f },
			{ -1.9f, -0.65f },
			{ 2.8f, 0.95f },
			{ -0.25f, -1.10f },
		} };
		for (const auto& [expectedYaw, expectedPitch] : cases) {
			const Vec3 dir = OrbitLookDirection(expectedYaw, expectedPitch);
			const Vec3 scaled{ dir.x * 3.5f, dir.y * 3.5f, dir.z * 3.5f };
			float yaw = 99.0f;
			float pitch = 99.0f;
			Check(OrbitDirectionToAngles(scaled, yaw, pitch), "OrbitDirectionToAngles accepts scaled valid direction");
			Check(Near(yaw, expectedYaw, 1e-4f) && Near(pitch, expectedPitch, 1e-4f),
				"OrbitDirectionToAngles round-trips OrbitLookDirection yaw and pitch");
		}

		float verticalYaw = 1.23f;
		float verticalPitch = 0.0f;
		Check(OrbitDirectionToAngles({ 0.0f, 0.0f, -1.0f }, verticalYaw, verticalPitch),
			"OrbitDirectionToAngles handles straight-down look vector");
		Check(Near(verticalYaw, 1.23f, 1e-5f) && verticalPitch < -1.4f,
			"vertical pole preserves caller fallback yaw and extracts steep downward pitch");

		float badYaw = 0.5f;
		float badPitch = 0.5f;
		Check(!OrbitDirectionToAngles({ 0.0f, 0.0f, 0.0f }, badYaw, badPitch),
			"zero direction is rejected");
		Check(!OrbitDirectionToAngles({ std::numeric_limits<float>::quiet_NaN(), 1.0f, 0.0f }, badYaw, badPitch),
			"NaN direction is rejected");
	}

	// 21. ComputeInputRouting: verifies the pure routing decision matrix across idle, orbit,
	//     pause/console menus, cursor menus, and Browser UI suppression (with and without native FreeCam).
	{
		using namespace OSF::Input;
		const std::uint32_t kBrowserFlags =
			kRouteSuppressRawMouse | kRouteConsumeThumbsticks |
			kRouteConsumeGamepadAfterDispatch | kRouteAllowNativeFreeCamera;

		// Idle frame: nothing engaged.
		const auto idle = ComputeInputRouting({});
		Check(!idle.engaged && !idle.captureOrbit && !idle.resetOrbitInputs,
			"idle frame stays unengaged");

		// Active scene orbit gameplay: captures mouse/keyboard/gamepad, stops thumbsticks from moving actor.
		const auto orbit = ComputeInputRouting({ .legacyButtons = true, .captureMouse = true });
		Check(orbit.engaged && orbit.dispatchLegacyButtons && orbit.captureOrbit &&
			orbit.stopOrbitThumbsticks && !orbit.resetOrbitInputs,
			"scene orbit captures mouse, keyboard, and gamepad while stopping actor thumbsticks");

		// Pause/console menu open: drops all dispatch/capture and resets orbit inputs.
		const auto paused = ComputeInputRouting({
			.legacyButtons = true, .captureMouse = true, .routingFlags = kBrowserFlags, .menuOwnsInput = true });
		Check(paused.engaged && !paused.dispatchLegacyButtons && !paused.captureOrbit &&
			paused.resetOrbitInputs &&
			!paused.consumeThumbsticksPreDispatch && !paused.consumeGamepadPostDispatch,
			"pause/console menu blocks all OSF capture/consumption and resets orbit state");

		// Cursor menu open (no external suppression): suspends orbit steering and resets orbit inputs.
		const auto cursor = ComputeInputRouting({ .captureMouse = true, .cursorMenuOpen = true });
		Check(!cursor.captureOrbit && cursor.resetOrbitInputs,
			"cursor menu suspends orbit steering and resets orbit inputs consistently");

		// Browser UI open while orbit capture is active: suppresses all orbit steering (no 1-frame pulses),
		// resets orbit inputs, and consumes thumbsticks + post-dispatch gamepad.
		const auto browser = ComputeInputRouting({ .captureMouse = true, .routingFlags = kBrowserFlags });
		Check(!browser.captureOrbit && browser.resetOrbitInputs &&
			browser.consumeThumbsticksPreDispatch && browser.consumeGamepadPostDispatch,
			"Browser UI suppression gates orbit capture consistently with resetOrbitInputs");

		// Browser UI open + native FreeCam active: AllowNativeFreeCamera lets engine receive thumbsticks.
		const auto browserFreeCam = ComputeInputRouting({
			.captureMouse = false, .routingFlags = kBrowserFlags, .nativeFreeCamGamepad = true });
		Check(!browserFreeCam.consumeThumbsticksPreDispatch && browserFreeCam.consumeGamepadPostDispatch,
			"AllowNativeFreeCamera lets thumbsticks reach native FreeCam while Browser UI is open");

		// Granular gamepad suppression: consumer claims DPad + shoulders while orbit keeps mouse, sticks, and triggers.
		const auto partialPad = ComputeInputRouting({
			.captureMouse = true,
			.routingFlags = kRouteSuppressOrbitDpad | kRouteSuppressOrbitShoulders | kRouteSuppressSceneMenu });
		Check(partialPad.captureOrbit && !partialPad.resetOrbitInputs &&
			!partialPad.captureOrbitDpad && !partialPad.captureOrbitShoulders &&
			partialPad.captureOrbitTriggers && partialPad.captureOrbitThumbsticks &&
			partialPad.stopOrbitThumbsticks,
			"granular gamepad flags release DPad/shoulders while preserving orbit mouse, triggers, and sticks");

		// SuppressOrbitThumbsticks keeps mouse orbit active without stealing or stopping thumbsticks.
		const auto noSticks = ComputeInputRouting({
			.captureMouse = true,
			.routingFlags = kRouteSuppressOrbitThumbsticks | kRouteSuppressOrbitTriggers });
		Check(noSticks.captureOrbit && !noSticks.captureOrbitThumbsticks && !noSticks.stopOrbitThumbsticks &&
			!noSticks.captureOrbitTriggers && noSticks.captureOrbitDpad && noSticks.captureOrbitShoulders,
			"SuppressOrbitThumbsticks and SuppressOrbitTriggers leave mouse, DPad, and shoulders active");

		// SuppressSceneMenu alone does not engage the input thunk when idle.
		const auto menuOnly = ComputeInputRouting({ .routingFlags = kRouteSuppressSceneMenu });
		Check(!menuOnly.engaged && !menuOnly.captureOrbit,
			"SuppressSceneMenu alone keeps idle input thunk unengaged");

		const auto locked = ComputeInputRouting({ .playerLocked = true });
		Check(locked.engaged && locked.blockJump && !locked.captureOrbit && !idle.blockJump && !orbit.blockJump,
			"Jump belongs to the player lock, independent of camera mode");
		Check(!ComputeInputRouting({ .menuOwnsInput = true, .playerLocked = true }).blockJump &&
			!ComputeInputRouting({ .cursorMenuOpen = true, .playerLocked = true }).blockJump &&
			!ComputeInputRouting({ .routingFlags = kRouteSuppressRawMouse, .playerLocked = true }).blockJump,
			"menus keep their own input");
		JumpButtons jump;
		const JumpButtons::Button key{ 0, 0, 0x4A }, pad{ 2, 1, 0x8000 };
		Check(!jump.Consume(key, true, true, "Jump", false) &&
			!jump.Consume(key, true, false, "Jump", true) && !jump.Consume(key, false, false, "Jump", true),
			"a pre-scene jump keeps its release");
		Check(!jump.Consume(key, true, true, "Activate", true) &&
			jump.Consume(key, true, true, "Jump", true) && jump.Consume(pad, true, true, "Jump", true),
			"only translated Jump presses are captured, across devices");
		Check(jump.Consume(key, true, false, "", false) && jump.Consume(key, false, true, "", false) &&
			jump.Held() && jump.Consume(pad, false, false, "Jump", false) && !jump.Held(),
			"consume owned repeats and releases after unlock");
		Check(jump.Consume(key, true, true, "Jump", true) && !jump.Consume(key, true, true, "Accept", false) && !jump.Held(),
			"a fresh press retires stale ownership");
		jump.Consume(key, true, true, "Jump", true);
		jump.Clear();
		Check(!jump.Held() && !jump.Consume(key, false, false, "Jump", false), "device and world resets clear ownership");

		// Space is both the default Jump and the default Advance key.
		const auto scene = ComputeInputRouting({ .legacyButtons = true, .playerLocked = true });
		const JumpButtons::Button space{ 0, 0, 0x20 };
		const auto press = RouteButton(scene, jump, space, true, true, "Jump", false);
		Check(press.dispatchSceneKey && press.consumeJump, "a scene key sharing the Jump binding still dispatches");
		const auto repeat = RouteButton(scene, jump, space, true, false, "Jump", false);
		const auto release = RouteButton(scene, jump, space, false, false, "Jump", false);
		Check(!repeat.dispatchSceneKey && repeat.consumeJump && !release.dispatchSceneKey && release.consumeJump && !jump.Held(),
			"a shared key dispatches once per press");
		const auto other = RouteButton(scene, jump, key, true, true, "Activate", false);
		Check(other.dispatchSceneKey && !other.consumeJump, "scene keys without a Jump binding stay unconsumed");
		const auto noScene = RouteButton(locked, jump, space, true, true, "Jump", false);
		Check(!noScene.dispatchSceneKey && noScene.consumeJump, "a lock without scene controls only consumes Jump");
		jump.Clear();
		const auto menu = ComputeInputRouting({ .legacyButtons = true, .menuOwnsInput = true, .playerLocked = true });
		const auto inMenu = RouteButton(menu, jump, space, true, true, "Jump", false);
		Check(!inMenu.dispatchSceneKey && !inMenu.consumeJump, "a menu keeps a key shared by Jump and a scene control");
	}

	// 22. Non-finite inputs (NaN / Inf) in Enter and Step must not corrupt OrbitCamera state.
	{
		const float nanVal = std::numeric_limits<float>::quiet_NaN();
		const float infVal = std::numeric_limits<float>::infinity();

		OrbitEnterSeed badSeed;
		badSeed.castCentroid = { nanVal, infVal, -infVal };
		badSeed.castFloorZ = nanVal;
		badSeed.castSpread = infVal;
		badSeed.hasLongAxis = true;
		badSeed.longAxisX = nanVal;
		badSeed.longAxisY = infVal;
		badSeed.fallbackHeading = nanVal;
		badSeed.fallbackOrigin = { infVal, nanVal, 0.0f };

		OrbitCamera cam;
		cam.Enter(badSeed);

		OrbitInput badIn;
		badIn.mouseDx = nanVal;
		badIn.mouseDy = infVal;
		badIn.mouseWheel = nanVal;
		badIn.padRightX = nanVal;
		badIn.padRightY = -infVal;
		badIn.padLeftX = infVal;
		badIn.padLeftY = nanVal;
		badIn.padHeight = nanVal;
		badIn.padZoom = infVal;
		badIn.focusHeightDelta = nanVal;

		const OrbitPose p1 = cam.Step(1.0f / 60.0f, badIn);
		Check(std::isfinite(p1.position.x) && std::isfinite(p1.position.y) && std::isfinite(p1.position.z) &&
			std::isfinite(p1.forward.x) && std::isfinite(p1.forward.y) && std::isfinite(p1.forward.z) &&
			std::isfinite(p1.yaw) && std::isfinite(p1.pitch) && std::isfinite(p1.effectiveRadius) &&
			std::isfinite(cam.Azimuth()) && std::isfinite(cam.Elevation()) &&
			std::isfinite(cam.Radius()) && std::isfinite(cam.FocusBodyT()),
			"NaN/Inf seed and steering inputs never poison OrbitCamera pose or state");

		badIn.mousePanHeld = true;
		const OrbitPose p2 = cam.Step(1.0f / 60.0f, badIn);
		Check(std::isfinite(p2.position.x) && std::isfinite(p2.position.y) && std::isfinite(p2.position.z) &&
			std::isfinite(cam.PanOffset().x) && std::isfinite(cam.PanOffset().y) && std::isfinite(cam.PanOffset().z),
			"NaN/Inf pan inputs never poison OrbitCamera pan offset");
	}

	// 23. A skipped scene orbit must not leave collision disabled after the bunk scene.
	{
		struct CollisionSetting
		{
			bool enabled{ true };
			int writes{};
			bool GetBool() const { return enabled; }
			void SetBool(bool value) { enabled = value; ++writes; }
		} collision;
		OSF::Camera::ShipOrbitFallback fallback;
		bool inSpace = false;
		bool available = true;
		int lookups = 0;
		const auto tick = [&] {
			fallback.Tick([&] { return inSpace; }, [&] {
				++lookups;
				return available ? &collision : nullptr;
			});
		};

		fallback.SetRequested(true);
		tick();
		Check(lookups == 0 && collision.enabled, "a landed ship keeps native collision");
		inSpace = true;
		available = false;
		tick();
		Check(collision.writes == 0, "an unavailable camera setting leaves the scene alone");
		available = true;
		tick();
		fallback.SetRequested(true);
		tick();
		Check(!collision.enabled && collision.writes == 1, "repeated orbit cues keep the original value without redundant writes");
		collision.enabled = true;
		tick();
		Check(!collision.enabled, "collision stays off while the fallback owns the camera");
		inSpace = false;
		tick();
		Check(collision.enabled, "landing during the scene releases collision");

		inSpace = true;
		tick();
		fallback.SetRequested(false);
		tick();
		Check(collision.enabled, "release restores collision even while still in space");
		collision.enabled = false;
		const int before = collision.writes;
		fallback.SetRequested(true);
		tick();
		fallback.SetRequested(false);
		tick();
		Check(!collision.enabled && collision.writes == before, "a pre-disabled setting stays untouched on entry and exit");
		collision.enabled = true;
		fallback.SetRequested(true);
		fallback.SetRequested(false);
		tick();
		Check(collision.enabled && collision.writes == before, "reset before the first tick cancels the pending override");
	}

	// 24. FreeWalk selects the flight lights on entry, even inside a ship.
	{
		struct Player;
		struct Ship
		{
			bool inSpace{};
			Player* pilot{};
			bool IsInSpace(bool) const { return inSpace; }
			Player* GetSpaceshipPilot() const { return pilot; }
		} ship;
		struct Player
		{
			Ship* ship{};
			Ship* GetSpaceship() const { return ship; }
		} player, crew;

		int changes = 0;
		const auto apply = [&](Ship& target, OSF::Camera::ShipLightingMode mode) {
			++changes;
			Check(&target == &ship && static_cast<unsigned>(mode) == 1,
				"FreeWalk restores the current ship's native on-foot space lighting mode");
		};
		using OSF::Camera::RestoreFreeWalkLighting;
		RestoreFreeWalkLighting(static_cast<Player*>(nullptr), apply);
		RestoreFreeWalkLighting(&player, apply);
		player.ship = &ship;
		RestoreFreeWalkLighting(&player, apply);
		Check(changes == 0, "missing player, no ship and landed ship leave lighting untouched");
		ship.inSpace = true;
		ship.pilot = &player;
		RestoreFreeWalkLighting(&player, apply);
		Check(changes == 0, "pilot keeps flight lighting");
		ship.pilot = nullptr;
		RestoreFreeWalkLighting(&player, apply);
		Check(changes == 1, "on-foot entry restores the cabin lights once");
		ship.pilot = &crew;
		RestoreFreeWalkLighting(&player, apply);
		Check(changes == 2, "another pilot still leaves the player in the cabin on re-entry");
	}

	return Finish("OrbitCamera");
}
