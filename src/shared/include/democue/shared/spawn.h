#pragma once

#include <spawn.h>
#ifdef __APPLE__
#include <sys/spawn.h>  // IWYU pragma: export -- POSIX_SPAWN_SETSID; glibc has it in <spawn.h>
#endif

// POSIX names the process environment `environ`; neither libc's header has to declare it.
// NOLINTBEGIN(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)
extern char** environ;
// NOLINTEND(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)

namespace democue {

// Sets `flags` and leaves the child only fds below `first_closed`. macOS has a spawn flag for it;
// glibc closes them as a file action, so call this after the dup2 and open actions.
inline void keep_fds_below(posix_spawnattr_t& attributes, posix_spawn_file_actions_t& actions,
                           short flags, int first_closed) {
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
  static_cast<void>(actions);
  static_cast<void>(first_closed);
  // NOLINTNEXTLINE(bugprone-signed-bitwise): POSIX spawn flags are a signed short
  posix_spawnattr_setflags(&attributes, static_cast<short>(flags | POSIX_SPAWN_CLOEXEC_DEFAULT));
#else
  posix_spawnattr_setflags(&attributes, flags);
  posix_spawn_file_actions_addclosefrom_np(&actions, first_closed);
#endif
}

}  // namespace democue
