#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""savedtrim.sh runs as root over every game's folder: any set of saved translations ends under 1 GB, the
least recently played ones go first, and nothing else on the phone is touched. The files are sparse."""

import fcntl
import os
import shutil
import subprocess
import tempfile

import module_common as prop

SCRIPT = os.path.join(prop.ROOT, "module/ksu/savedtrim.sh")
LIMIT = 1 << 30
SHELLS = [["busybox", "sh"], ["dash"]]
# A function: busybox sh takes its own pidof before one on the PATH.
WITH_PIDOF = 'pidof() { grep -qxF -- "$1" "$TB32_RUNNING"; }; . "$0"'


class Phone:
    def __init__(self, random):
        self.random = random
        self.top = tempfile.mkdtemp(prefix="tb32-trim-")
        self.root = os.path.join(self.top, "user")
        self.cwd = os.path.join(self.top, "cwd")
        self.state = os.path.join(self.top, "state")
        os.mkdir(self.root)
        os.mkdir(self.cwd)
        self.saved = {}     # path -> (time, size)
        self.others = []    # must stay whatever happens
        self.running = set()
        self.held = {}      # path -> open file

    def close(self):
        for f in self.held.values():
            f.close()
        shutil.rmtree(self.top)

    def file(self, path, size, time):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.truncate(size)
        os.utime(path, (time, time))

    def translations(self, user, package):
        return os.path.join(self.root, str(user), package, "code_cache/translations")

    def games(self, count, big):
        random = self.random
        for i in range(count):
            user = random.choice([0, 0, 0, 10, 999])
            package = random.choice(["com.game", "org.a_b.c", "com.game.x"]) + str(random.randrange(4))
            name = "%s-f%dl%dn%dc%d.tb32code" % (package, random.randrange(2), random.randrange(2), random.randrange(2),
                                                 random.randrange(8))
            path = os.path.join(self.translations(user, package), name)
            time = 1_700_000_000 + random.choice([random.randrange(20), random.randrange(10 ** 8)])
            size = random.choice([0, 1, 1023, 1024, 1025, random.randrange(big), random.randrange(big), big])
            self.file(path, size, time)
            self.saved[path] = (time, size)
            if random.random() < 0.1:
                self.running.add(package)
            if random.random() < 0.1 and path not in self.held:
                self.held[path] = open(path, "rb")
                fcntl.flock(self.held[path], fcntl.LOCK_EX)
            if random.random() < 0.3:
                other = random.choice([
                    path + ".tmp", os.path.join(self.translations(user, package), "deep", name),
                    os.path.join(self.root, str(user), package, "code_cache", name),
                    os.path.join(self.root, str(user), package, "files/translations", name),
                    os.path.join(self.root, name), os.path.join(self.cwd, name)])
                self.file(other, big, 1)
                self.others.append(other)

    def run(self):
        with open(os.path.join(self.top, "running"), "w") as f:
            f.write("".join(p + "\n" for p in sorted(self.running)))
        self.shell = self.random.choice(SHELLS)
        done = subprocess.run(self.shell + ["-c", WITH_PIDOF, SCRIPT, self.state, self.root], cwd=self.cwd,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=dict(os.environ, TB32_RUNNING=f.name))
        return done.returncode, done.stdout.decode(errors="replace")

    def broken(self):
        """What is wrong after a run, from the files alone, or None."""
        gone = {p for p in self.saved if not os.path.exists(p)}
        busy = {p for p in self.saved if p in self.held or p.split("/code_cache/")[0].rsplit("/", 1)[1] in self.running}
        free = [p for p in self.saved if p not in gone and p not in busy]
        before = sum(size for _, size in self.saved.values())
        after = before - sum(self.saved[p][1] for p in gone)
        for path in self.others:
            if not os.path.lexists(path):
                return "deleted %s, not a saved translation" % path[len(self.top):]
        if gone & busy:
            return "deleted the file of a running game: %s" % sorted(gone & busy)[0][len(self.top):]
        if before <= LIMIT - 1024 * len(self.saved) and gone:
            return "%d MB were under the limit, deleted %d files" % (before >> 20, len(gone))
        if after > LIMIT and free:
            return "%d MB left, and %d files could still go" % (after >> 20, len(free))
        newest = max((self.saved[p][0] for p in gone), default=0)
        if any(self.saved[p][0] < newest for p in free):
            return "an older file stayed and a newer one went"
        # The last one to go was still needed (sizes count in whole KB).
        last = [self.saved[p][1] for p in gone if self.saved[p][0] == newest]
        if gone and after + max(last) <= LIMIT - 1024 * len(self.saved):
            return "went on deleting under the limit: %d MB left" % (after >> 20)
        if os.path.exists(os.path.join(self.state, "savedtrim.run")):
            return "the guard folder stayed: no later run does anything"

    def tell(self):
        return "%s; [time, bytes, state] %s" % (" ".join(self.shell), sorted(
            (t - 1_700_000_000, s, "held" if p in self.held else "", os.path.basename(p)) for p, (t, s) in self.saved.items()))


def phone(body):
    def run(random):
        p = Phone(random)
        try:
            why = body(random, p) or p.broken()
            return why and "%s; %s" % (why, p.tell())
        finally:
            p.close()
    return run


def any_games(random, p):
    # Each game's file may be 256 MB and no game sees the others': 40 games filled the phone.
    p.games(random.randint(0, 14), random.choice([1 << 20, 256 << 20, 256 << 20, 400 << 20]))
    status, out = p.run()
    if status != 0 or out:
        return "exit status %d, printed %r" % (status, out)


def odd_names(random, p):
    # The folder belongs to the game: it can put any name there. None may cost another game its file.
    p.games(random.randint(1, 8), 100 << 20)
    odd = random.choice(["a\n9999999999 %d x.tb32code" % (LIMIT // 512), "a\n0 9 victim.tb32code",
                         "a\n0 %d victim.tb32code" % (LIMIT // 512), "a\nb c d.tb32code",
                         "a b  c.tb32code", "-rf.tb32code", "*.tb32code", "$(reboot).tb32code", "'\".tb32code",
                         "a\\n0 9999999 b.tb32code", "\\c.tb32code"])
    path = os.path.join(p.translations(0, "com.odd"), odd)
    p.file(path, random.choice([0, 5000]), 1_700_000_000 + random.randrange(10 ** 8))
    victim = os.path.join(p.cwd, "victim.tb32code")
    p.file(victim, 1, 1)
    p.others.append(victim)
    before = sum(size for _, size in p.saved.values())
    p.run()
    if p.broken() and before <= LIMIT:
        return "a game named its file %r" % odd


def linked_folders(random, p):
    # A game can also make its folder a link to someone else's.
    p.games(random.randint(1, 5), 200 << 20)
    outside = os.path.join(p.top, "outside")
    p.file(os.path.join(outside, "translations", "x.tb32code"), 1000 << 20, 1)
    p.others.append(os.path.join(outside, "translations", "x.tb32code"))
    other = os.path.join(p.translations(0, "com.other"), "com.other-f1l1n1c0.tb32code")
    p.file(other, 600 << 20, 1_700_000_000)
    p.saved[other] = (1_700_000_000, 600 << 20)
    target = random.choice([outside, os.path.join(p.root, "0/com.other/code_cache")])
    odd = os.path.join(p.root, "0/com.odd")
    if random.random() < 0.5:
        os.makedirs(odd)
        os.symlink(target, os.path.join(odd, "code_cache"))
        what = "code_cache"
    else:
        os.makedirs(os.path.join(odd, "code_cache"))
        os.symlink(os.path.join(target, "translations"), os.path.join(odd, "code_cache/translations"))
        what = "translations"
    p.run()
    if p.broken():
        return "a game made its %s a link to %s" % (what, target[len(p.top):])


prop.check("savedtrim keeps the newest under 1 GB", 80, phone(any_games))
prop.check("savedtrim is not fooled by a file name", 60, phone(odd_names))
prop.check("savedtrim does not follow a linked folder", 40, phone(linked_folders))
prop.finish()
