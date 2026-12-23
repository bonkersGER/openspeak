#pragma once

// What the program does, for finding out later what went wrong. Lines go nowhere until a
// program sets a sink, so tests and the command line client stay quiet. Never log chat text or
// passwords. Not for the audio threads: a sink may write to a file.

#include <functional>
#include <string>
#include <string_view>

namespace openspeak::log {

enum class Level { Info, Warning, Error };

using Sink = std::function<void(Level, std::string_view)>;

/// Where lines go from now on; an empty sink for nowhere. Safe from any thread.
void setSink(Sink sink);

void write(Level level, std::string_view text);

inline void info(std::string_view text) { write(Level::Info, text); }
inline void warning(std::string_view text) { write(Level::Warning, text); }
inline void error(std::string_view text) { write(Level::Error, text); }

/// A text of the server, for a line of the log: only its beginning if it is long, as the server
/// may send anything. In UTF-8, cut between whole characters.
std::string brief(std::string_view text);

}  // namespace openspeak::log
