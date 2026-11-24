// Who owns the engine's subsystems, and what happens when nobody does (0.23.4, scope item 4).
//
// The four subsystems - diagnostics, the job system, the entity manager, the asset registry -
// are constructed and owned by an EngineContext (0.23.1). Their `instance()` accessors still
// have a fallback for a program that builds no context: a function-local default, which is how
// the engine behaved before it had an owner and what keeps the headless suites and the Python
// tooling running mid-rework.
//
// A silent fallback is the thing that hides a missing owner, so it is no longer silent. While
// an EngineContext is alive it declares strict ownership here; any reach for a subsystem that
// then lands on a default is a bug in the caller, is counted, and says so on stderr once per
// subsystem. A test can assert the count is zero, which is what makes "the context owns them"
// a fact rather than an intention.
//
// Nothing in core knows what an EngineContext is: it sets the flag, core only reports.

#ifndef MARE_CORE_SERVICES_HH
#define MARE_CORE_SERVICES_HH

namespace mare::core {

void services_set_strict(bool on);     // EngineContext: true while it lives
bool services_strict();

// Called by a subsystem's instance() when it is about to hand out the ownerless default.
// Counts always; prints once per distinct `what`, and only under strict ownership.
void services_note_fallback(const char *what);
int  services_fallback_count();        // for tests and the dashboard
void services_reset_counters();        // tests

}  // namespace mare::core

#endif
