#pragma once

namespace OSF::Serialization::SaveSafety
{
	// Call at kPostDataLoad. Installs the requested-save dispatch hook and save/load event sinks.
	void RegisterLoadEventSinks();

	// Frame hook only. Closes a save window whose end never arrived once it has spanned
	// kMaxSaveWindowMs of running frames, so suspended work and held fades cannot wait forever.
	void Tick();

	// Orchestrates world-reset teardown across Layer C services, Layer B sinks, and Layer A graphs.
	void OnWorldReset(const char* a_reason);
}
