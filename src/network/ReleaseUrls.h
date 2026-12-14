#pragma once

// This fork's own releases, NOT upstream's. Pointed at crosspoint-reader until 0.24.1,
// which meant Check for Updates offered upstream CrossPoint builds: a different firmware,
// with different settings and a different feature set, installed straight over lector.
//
// The repository is named by its GitHub id, not by owner/name: the id survives a rename
// of the account or the repository, where the old name only works as long as GitHub's
// redirect does. 1289221091 is the lector repository.
namespace release_urls {

// Only stable releases are returned here — /releases/latest skips prereleases, and every
// release-candidate and experimental tag is published as one.
inline constexpr char LATEST[] = "https://api.github.com/repositories/1289221091/releases/latest";

// The full list, newest first, prereleases included. Only Install Other
// Firmware asks for this: on a reader whose USB flashing the vendor locked, a
// prerelease may be the only build that can rescue it, and /releases/latest
// hides prereleases by design.
inline constexpr char LIST[] = "https://api.github.com/repositories/1289221091/releases?per_page=1";

}  // namespace release_urls
