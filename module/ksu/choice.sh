#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# What the user picked for one game in the Throwback32 app, from the game's next start. Usage, as root:
#   choice.sh framerate <package> <Hz>        the rate the game's window gets
#   choice.sh fpslimit <package> <30 or 60>   Asphalt 8's 60 fps switch
#   choice.sh apply                           every choice again, "Play offline" too (service.sh)
# They are kept in root's own folder, one line "<name>.<package>=<number>" each, for every user of the phone. The game
# gets a property (tb32_choice, common.sh).
MODDIR=${0%/*}
. "$MODDIR/common.sh"
CHOICES=$TB32_STATE/choices

if [ "$1" = apply ]; then
  # The list offline.sh keeps.
  [ ! -f "$TB32_STATE/offline" ] || while read -r pkg; do tb32_choice offline "$pkg" 1; done < "$TB32_STATE/offline"
  [ ! -f "$CHOICES" ] || while IFS='=' read -r choice value; do
    tb32_choice "${choice%%.*}" "${choice#*.}" "$value"
  done < "$CHOICES"
  exit 0
fi
usage() { echo "usage: choice.sh framerate|fpslimit <package> <number> | apply"; exit 2; }
case "$1" in framerate | fpslimit) ;; *) usage ;; esac
case "$2" in '' | *[!A-Za-z0-9._]*) usage ;; esac
case "$3" in '' | *[!0-9]* | ????*) usage ;; esac
others=$([ ! -f "$CHOICES" ] || while IFS= read -r line; do
  [ "${line%=*}" = "$1.$2" ] || echo "$line"
done < "$CHOICES")
mkdir -p "$TB32_STATE"
tb32_put "$CHOICES" "$others${others:+
}$1.$2=$3" && tb32_choice "$1" "$2" "$3"
