#!/bin/zsh
# Golden screenshots: every page of every profile, at the extreme values the
# `render` scenario draws plus the TRIP pictures from `trip`, compared pixel for
# pixel (by SHA-256) with the reference list in tools/stress/golden/pages.sha256.
#
#   tools/stress/golden.sh            check the pictures from the last run_fast.sh
#   tools/stress/golden.sh update     accept the current pictures as the reference
#                                     (only after looking at the changed ones)
# Exit 1 if any page changed, appeared or disappeared.
HERE="${0:A:h}"
PICS="$HERE/build/results/render"
REF="$HERE/golden/pages.sha256"
[[ -d "$PICS" ]] && ls "$PICS"/*.ppm >/dev/null 2>&1 || { echo "No pictures in $PICS: run tools/stress/run_fast.sh first"; exit 2; }
NOW=$(cd "$PICS" && shasum -a 256 *.ppm | sort -k2)
if [[ "$1" == update ]]; then
  mkdir -p "${REF:h}"; print -r -- "$NOW" > "$REF"; echo "Reference updated: $(wc -l < "$REF") pages"; exit 0
fi
[[ -f "$REF" ]] || { echo "No reference yet: run '$0 update' once the pictures look right"; exit 2; }
bad=0
diff <(print -r -- "$NOW") "$REF" | while read -r side sum name; do
  case $side in
    "<") if grep -q " $name\$" "$REF"; then echo "CHANGED  $PICS/$name"; else echo "NEW      $PICS/$name"; fi; bad=1 ;;
    ">") print -r -- "$NOW" | grep -q " $name\$" || { echo "MISSING  $name"; bad=1; } ;;
  esac
done
(( bad )) && exit 1
echo "All $(wc -l < "$REF") pages match the reference"
