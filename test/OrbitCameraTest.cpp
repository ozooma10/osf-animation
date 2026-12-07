#include "Check.h"

#include "Camera/OrbitCamera.h"

#include <cmath>
#include <numbers>

using OSF::Camera::OrbitCamera;
using OSF::Camera::OrbitConfig;
using OSF::Camera::OrbitEnterSeed;
using OSF::Camera::OrbitInput;
using OSF::Camera::OrbitLookDirection;
using OSF::Camera::OrbitPose;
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

	// 9. Additive pan offset + recenter.
	{
		OrbitCamera cam;
		cam.Enter(MakeStandingPairSeed());
		for (int i = 0; i < 150; ++i) (void)cam.Step(1.0f / 60.0f, {});

		OrbitInput pan;
		pan.keyPanRight = 1.0f;
		for (int i = 0; i < 30; ++i) (void)cam.Step(1.0f / 60.0f, pan);
		Check(Dist(cam.PanOffset(), {}) > 1.0f, "WASD pan moves additive pan offset");

		OrbitInput recenter;
		recenter.recenterPan = true;
		(void)cam.Step(1.0f / 60.0f, recenter);
		for (int i = 0; i < 60; ++i) (void)cam.Step(1.0f / 60.0f, {});
		Check(Dist(cam.PanOffset(), {}) < 0.02f, "recenter smoothly returns pan offset to zero");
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

	return Finish("OrbitCamera");
}
