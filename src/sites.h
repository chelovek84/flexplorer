// sites.h - saved connections and the Site Manager dialog.
#pragma once

#include "backend.h"

#include <FL/Fl_Preferences.H>

#include <string>
#include <vector>

namespace sites {

// Loads/saves ~/.config/flexplorer/flexplorer.prefs (kept private: mode 0600).
void load(Fl_Preferences &prefs);
void save(Fl_Preferences &prefs);
std::vector<Site> &all();
Site *find(const std::string &id);

// Shows the Site Manager. Returns the id of the site to connect to, or ""
// if the dialog was just closed. `select_id` picks the site shown first.
std::string manager(Fl_Preferences &prefs, const std::string &select_id);

// The secret the user typed for this session, for sites that don't save it.
void set_session_secret(const std::string &id, const std::string &secret);
bool needs_secret(const Site &s);  // secret not saved and not typed yet
// Fills the secret in from the session store; false if still missing.
bool apply_session_secret(Site &s);

}  // namespace sites
