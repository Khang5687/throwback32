#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# "Play offline": chosen games get no network, every other app keeps it. For old games that wait for ever on a
# server that is gone and start fine without a network (Asphalt 8 3.9.0). Usage, as root:
#   offline.sh on|off <package>     now, and in every later boot
#   offline.sh apply                the stored list again (service.sh: Android forgets the rules at a reboot)
# It is Android's own firewall for one app. Android 14 (late updates) and newer have the commands; on an older one
# "on" changes nothing and answers 1. Android still names the Wi-Fi to such a game, as "blocked", and an ad library
# crashed on that (Hill Climb Racing 1.41.0). So the game's next start also finds a property (tb32_choice, common.sh):
# it then hears what a phone in flight mode says.
MODDIR=${0%/*}
. "$MODDIR/common.sh"
LIST=$TB32_STATE/offline

net() { cmd connectivity "$@" < /dev/null 2> /dev/null; }

deny() {
  net set-chain3-enabled true > /dev/null
  net set-package-networking-enabled false "$1" > /dev/null
  [ "$(net get-chain3-enabled)" = chain:enabled ] && [ "$(net get-package-networking-enabled "$1")" = "$1:deny" ]
}
allow() { net set-package-networking-enabled true "$1" > /dev/null; }

# keep <packages, one per line>
keep() { if [ -n "$1" ]; then tb32_put "$LIST" "$1"; else rm -f "$LIST"; fi; }

if [ "$1" = apply ]; then
  [ -f "$LIST" ] || exit 0
  while read -r pkg; do
    deny "$pkg" || tb32_log "offline: $pkg still has the network (not installed, or this Android has no switch for one app)"
  done < "$LIST"
  exit 0
fi
case "$2" in '' | *[!A-Za-z0-9._]*) echo "usage: offline.sh on|off <package> | apply"; exit 2 ;; esac
others=$(grep -vxF "$2" "$LIST" 2> /dev/null)
case "$1" in
  on)
    if ! deny "$2"; then
      allow "$2"
      echo "this phone cannot take the network from $2"
      exit 1
    fi
    tb32_choice offline "$2" 1 || tb32_log "offline: $2 keeps Android's own answers about the network"
    keep "$others${others:+
}$2" ;;
  off)
    allow "$2"
    tb32_choice offline "$2" ''
    keep "$others" ;;
  *) echo "usage: offline.sh on|off <package> | apply"; exit 2 ;;
esac
tb32_log "offline: $1 $2"
