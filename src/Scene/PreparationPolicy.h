#pragma once

#include "Preparation/Coordinator.h"

namespace OSF::Scene
{
	using TransitionOrigin = Preparation::Origin;

	constexpr bool IsAutomaticTransition(TransitionOrigin origin)
	{
		return origin == TransitionOrigin::TimedCue || origin == TransitionOrigin::PlaybackCompletion;
	}

	// An automatic boundary is consumed once. Resuming after refusal would strand a
	// one-shot cue or completed stage; only untouched manual attempts may resume.
	constexpr bool MayResumePreparedSource(Preparation::Kind kind, bool automatic,
		bool cancelled, bool applied, bool exitFired)
	{
		return kind != Preparation::Kind::Start && !automatic && !cancelled &&
		       !applied && !exitFired;
	}

	// Latches a Stop request that arrives during a non-terminal transitioning window (without an
	// active preparation handle) and escalates cause precedence so Interrupted is never downgraded.
	template <class Cause>
	struct PendingStopLatch
	{
		bool  pending = false;
		Cause cause{};

		void Latch(Cause a_cause, Cause a_interrupted) noexcept
		{
			if (!pending || a_cause == a_interrupted) {
				cause = a_cause;
			}
			pending = true;
		}

		bool Consume(Cause& a_outCause) noexcept
		{
			if (!pending) {
				return false;
			}
			pending = false;
			a_outCause = cause;
			return true;
		}
	};

	template <class Cause>
	constexpr void RecordStopCause(std::optional<Cause>& a_slot, Cause a_cause, Cause a_interrupted) noexcept
	{
		if (!a_slot.has_value() || a_cause == a_interrupted) {
			a_slot = a_cause;
		}
	}
}
