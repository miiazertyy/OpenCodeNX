// ovl_disk.hpp: OpenCodeNX's sessions read straight from the SD card, the
// way the app writes them (src/core/session.cpp), so the overlay shows the
// conversations whether OpenCodeNX answers or not: paused behind the HOME
// menu, closed, or busy.
//
// The list comes from sessions/sessions.index. A session's last messages
// come from <id>.json and the changes in <id>.log, read a piece at a time:
// only the last messages are kept, and each long string is cut to its end
// before it's parsed, so a session of many MB fits in the overlay's memory.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "../../src/core/json.hpp"

namespace ovl {

constexpr const char* kNoSessions = "no sessions on the SD card yet";

// The newest `limit` sessions (not a subagent's), newest first, in the
// shape of the agent's GET /session: {id, title, messages, time: {updated}}.
// An empty array, and err set, when there's no index to read.
oc::Json disk_sessions(const std::string& dir, size_t limit, std::string* err = nullptr);

// A session's last `limit` messages, in the shape of the agent's
// GET /session/<id>/brief: {id, role, text, tools: [{title, status}],
// error?, done}. title gets the session's title. Null and err set when the
// session isn't there.
oc::Json disk_brief(const std::string& dir, const std::string& id, size_t limit, std::string* title = nullptr,
                    std::string* err = nullptr);

// What changes when the session does: the size and time of <id>.json and
// <id>.log, so a session is read again only when it changed.
std::string disk_stamp(const std::string& dir, const std::string& id);

}  // namespace ovl
