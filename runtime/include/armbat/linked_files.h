// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Expansion files (.obb) a game has before they are copied.
//
// The user picks a file of a gigabyte in his downloads, and the game starts
// at once (ObbLinks.kt). A copy goes into the game's expansion folder behind
// it. Until the copy is there, the game must find the file in that folder: by
// a path it puts together itself, in Java or in native code. The folder is on
// the shared storage, which has no links. So the calls that take a path answer
// for the file here: the guest kernel's, and those of Android's Java libraries
// (HookPlatform).
//
// The picked file is the user's and is only ever opened for reading. A game
// that deletes or replaces its expansion file ends the link, and its copy.
//
// A link is a record, a small file `<records>/<package>/<name>`:
//     the picked file's size
//     its time of change, in milliseconds
//     its path
// and more lines that only the app reads. It is read at each call, so a link
// ends for every process at the moment its record is deleted. The copy is in
// the folder before that: a game always finds one of the two. A picked file
// that is gone, unreadable or not the one that was picked is not there.
#pragma once

#include <string>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>

namespace armbat::linked_files {

// From now on `folder`/<package>/<name> may be a link with a record below
// `records`. Costs nothing before the first call.
void Use(const std::string& folder, const std::string& records);

// The C library's calls, which know the links. A link opened for reading and
// writing can be read: some games ask for both and only read.
int Open(const char* path, int flags, mode_t mode);
int Stat(const char* path, struct stat* status);
int Lstat(const char* path, struct stat* status);
int Access(const char* path, int mode);
int Unlink(const char* path);
int Remove(const char* path);
int Rename(const char* from, const char* to);

// The whole path of `name` in the open folder `directory` when a link may be
// there, else `name` as it is: the calls above know a file by its whole path.
std::string Whole(int directory, std::string name);

// The linked files of the folder `path` that a listing of it does not show.
std::vector<std::string> Unlisted(const char* path);

// Makes the loaded `libraries` (file names) call the functions above and list
// links as files of their folder. Answers how many calls were changed.
int Hook(const std::vector<std::string>& libraries);

// Hook for Android's Java file classes.
int HookPlatform();

}  // namespace armbat::linked_files
