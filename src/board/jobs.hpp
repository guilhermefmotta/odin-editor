// Other jobs the editor runs on its own (a clone, …) for the Background panel's "Other jobs": a job
// says itself here (UI thread), the panel lists it with its last line and offers Stop / Open. A
// finished one stays a few minutes with ✓ / ✕, like the others.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace ed::jobs {

struct Job {
	std::string id;          // stable ("clone:/Users/alice/dev/app")
	std::string name;        // "Clone acme/web-app"
	std::string group_title; // "Git clone"
	std::string project;     // the folder's name
	std::string badge;       // a host ("SSH: box")
	std::string last_line;   // "Receiving objects 45% · 450/1000, 1.2 MiB"
	double since = 0.0;      // epoch seconds
	double ended = 0.0;      // epoch seconds (0: it runs)
	bool failed = false, stopped = false;
	std::function<void()> stop, open; // what Stop / Open do (empty: no such button)
};

// adds or replaces (by id)
void set(Job job);
// a job by id (null when gone)
const Job* find(const std::string& id);
void remove(const std::string& id);
// the jobs, the ended ones older than `keep` seconds dropped first
const std::vector<Job>& list(double keep = 600.0);
// told on every change (the Background panel)
void on_change(std::function<void()> listener);
double now();

} // namespace ed::jobs
