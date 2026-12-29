#!/bin/bash
#
# Signs the macOS apps and plugins with Apple's certificate, has Apple notarize
# them, and checks the result. The release workflow uses it, and so can anybody
# on a Mac.
#
#   apple_sign.sh sign  --identity <name|-> --out <new folder> [options] <file>...
#   apple_sign.sh check [--adhoc] [--no-start] <file>...
#
# sign: a <file> is a disk image (.dmg), an app (.app) or a plugin (.dylib). It
# is never changed: the signed copy, under the same name, goes to --out. That
# folder mustn't exist yet, and it only appears once everything in it is done. The
# apps in an image are signed and put in a new image with everything else that was
# in it, except hidden files.
#   --identity  the certificate's full name in the keychain, "Developer ID
#               Application: <name> (<team>)", or "-" for a try without a
#               certificate (ad hoc: no timestamp, no notarizing)
#   --keychain <file>  look for the certificate only in this keychain
#   --notary-key <file.p8> --notary-key-id <id> --notary-issuer <id>
#               an App Store Connect team key. With it, images and plugins are
#               notarized, and the images carry Apple's ticket. Without it they
#               are only signed, and the last line says so. An app by itself is
#               never notarized: put it in an image.
#   --notary-timeout <30m>  how long Apple may take for one file
#   --entitlement <name>  something the hardened runtime must let the programs
#               do, for example com.apple.security.cs.allow-jit; may be repeated.
#               None by default. With "-" the programs may always load libraries
#               of any signer: no file has a team there, and macOS would refuse
#               every library.
#
# check: what a user's Mac says about a finished image, app or plugin: its
# signature, Apple's notarization, the ticket on an image, and that `revere
# --version` starts. "all good" at the end is the only sign that a file is ready
# for people. --adhoc: for a file signed with "-", so nothing of Apple's is asked
# for. --no-start: start nothing.
#
# No key or password is an argument of any command here. The certificate stays
# in the keychain, and the notary key in its file.
#
set -uo pipefail
export LC_ALL=C

# What the hardened runtime lets the programs do besides the usual: nothing.
# Every library and plugin they load carries the same team as they do. ORC (in
# GStreamer) and PCRE2 (in GLib) would compile code while they run, and work
# without it when they may not.
entitlements=""

work=""; mounts=()
die() { echo "::error::$*" >&2; exit 1; }
usage() { sed -n '3,38p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }

cleanup() {
  local m
  for m in ${mounts[@]+"${mounts[@]}"}; do
    if [ -d "$m" ]; then hdiutil detach "$m" -quiet >/dev/null 2>&1 || hdiutil detach "$m" -force -quiet >/dev/null 2>&1; fi
  done
  [ -z "$work" ] || rm -rf "$work"
}
trap cleanup EXIT

# Runs a command until it works, at most $1 times with $2 seconds between.
retry() {
  local n="$1" wait="$2" i; shift 2
  for ((i = 1; i <= n; i++)); do
    "$@" && return 0
    [ "$i" -eq "$n" ] || { echo "again in $wait s ($i of $n failed): $1 ${2:-}" >&2; sleep "$wait"; }
  done
  return 1
}

open_image() {  # $1 = image, $2 = empty folder to mount it on
  mkdir -p "$2" || return 1
  hdiutil attach "$1" -nobrowse -readonly -noverify -noautoopen -mountpoint "$2" -quiet || return 1
  mounts+=( "$2" )
}

close_image() {
  sync
  retry 5 3 hdiutil detach "$1" -quiet
}

is_macho() { file -b "$1" | grep -q 'Mach-O'; }
is_program() { file -b "$1" | grep -q 'Mach-O.*executable'; }
main_program() {  # $1 = .app
  local name
  name="$(plutil -extract CFBundleExecutable raw -o - "$1/Contents/Info.plist" 2>/dev/null)" || return 1
  [ -n "$name" ] && [ -f "$1/Contents/MacOS/$name" ] && echo "$1/Contents/MacOS/$name"
}

# ---------------------------------------------------------------- sign

identity=""; team=""; out=""; keychain=""
notary_key=""; notary_key_id=""; notary_issuer=""; notary_timeout="45m"

sign_one() {  # <file or app> [codesign option]...
  local f="$1"; shift
  local args=( --force --sign "$identity" )
  [ "$identity" = "-" ] || args+=( --timestamp )
  [ -z "$keychain" ] || args+=( --keychain "$keychain" )
  # Apple's timestamp service sometimes doesn't answer, so more than one try.
  retry 4 10 codesign "${args[@]}" "$@" "$f" >"$work/codesign.log" 2>&1 && return 0
  cat "$work/codesign.log" >&2
  return 1
}

sign_program() {  # <file or app>
  if [ -n "$entitlements" ]; then sign_one "$1" --options runtime --entitlements "$work/entitlements.plist"
  else sign_one "$1" --options runtime; fi
}

write_entitlements() {  # $1 = file
  local e
  {
    echo '<?xml version="1.0" encoding="UTF-8"?>'
    echo '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">'
    echo '<plist version="1.0"><dict>'
    for e in $entitlements; do echo "<key>$e</key><true/>"; done
    echo '</dict></plist>'
  } > "$1"
  plutil -lint -s "$1"
}

# From the inside out: every library, then every other file in Contents/MacOS,
# then programs beside the main one, then the app. --deep would do it in one
# go, but Apple says not to sign with it: it gives everything the same options.
sign_app() {
  local app="$1" main f n_lib=0 n_other=0 n_prog=0 nested
  main="$(main_program "$app")" || die "$app has no program"
  nested="$(find "$app/Contents" -type d \( -name '*.app' -o -name '*.framework' -o -name '*.bundle' -o -name '*.xpc' -o -name '*.appex' \) | head -1)"
  [ -z "$nested" ] || die "$nested is a bundle inside the app; this script can't sign one yet"

  # The build's own signatures and download marks go; Homebrew's libraries are read-only.
  chmod -R u+w "$app" || die "can't write to $app"
  xattr -cr "$app" || die "can't clear the attributes of $app"

  local programs=()
  while IFS= read -r -d '' f; do
    [ "$f" != "$main" ] || continue
    if is_program "$f"; then programs+=( "$f" ); continue; fi
    # macOS counts everything in Contents/MacOS as code, pictures and models
    # too, and the app's signature fails if one of them has none. For a file that
    # isn't Mach-O it goes into extended attributes: ditto and a disk image
    # keep those, a zip or an uploaded folder doesn't.
    if is_macho "$f"; then n_lib=$((n_lib+1))
    else case "$f" in "$app"/Contents/MacOS/*) n_other=$((n_other+1));; *) continue;; esac; fi
    sign_one "$f" || die "couldn't sign $f"
  done < <(find "$app/Contents" -type f ! -path '*/_CodeSignature/*' -print0)
  for f in ${programs[@]+"${programs[@]}"}; do
    n_prog=$((n_prog+1))
    sign_program "$f" || die "couldn't sign $f"
  done
  sign_program "$app" || die "couldn't sign $app"
  echo "signed $(basename "$app"): $n_lib libraries, $n_other other files in Contents/MacOS, $((n_prog+1)) program(s)"
}

# Reads every signature back: a file that was missed, or signed without a
# timestamp or by somebody else, would only show at Apple or on a user's Mac.
verify_file() {  # $1 = file, $2 = program|library|other
  local d
  d="$(codesign -dvvv "$1" 2>&1)" || { echo "::error::$1 isn't signed" >&2; return 1; }
  # Checking the app doesn't check its libraries: to it they're just files.
  codesign --verify --strict "$1" || { echo "::error::$1 has a damaged signature" >&2; return 1; }
  if [ "$identity" = "-" ]; then
    grep -qx 'Signature=adhoc' <<< "$d" || { echo "::error::$1 isn't signed ad hoc" >&2; return 1; }
  else
    grep -qxF "Authority=$identity" <<< "$d" || { echo "::error::$1 isn't signed by $identity" >&2; return 1; }
    grep -qxF "TeamIdentifier=$team" <<< "$d" || { echo "::error::$1 doesn't name team $team" >&2; return 1; }
    grep -q '^Timestamp=' <<< "$d" || { echo "::error::$1 has no secure timestamp" >&2; return 1; }
  fi
  if [ "$2" = program ]; then
    grep -qE '^CodeDirectory .*flags=0x[0-9a-f]+\([a-z,]*runtime' <<< "$d" || { echo "::error::$1 has no hardened runtime" >&2; return 1; }
  fi
}

verify_app() {
  local app="$1" main f kind bad=0 n=0 want got
  main="$(main_program "$app")" || die "$app has no program"
  while IFS= read -r -d '' f; do
    if is_program "$f"; then kind=program
    elif is_macho "$f"; then kind=library
    else case "$f" in "$app"/Contents/MacOS/*) kind=other;; *) continue;; esac; fi
    n=$((n+1))
    verify_file "$f" "$kind" || bad=1
    [ "$kind" = program ] || continue
    want="$(printf '%s\n' $entitlements | sort)"
    got="$(codesign -d --entitlements - --xml "$f" 2>/dev/null | plutil -convert xml1 -o - - 2>/dev/null | sed -n 's|.*<key>\(.*\)</key>.*|\1|p' | sort)"
    [ "$want" = "$got" ] || { echo "::error::$f has the entitlements: ${got:-none}" >&2; bad=1; }
  done < <(find "$app/Contents" -type f ! -path '*/_CodeSignature/*' -print0)
  codesign --verify --deep --strict --verbose=1 "$app" || bad=1
  [ "$bad" -eq 0 ] || die "$app isn't signed as it should be"
  echo "checked $(basename "$app"): $n signed files"
}

# Sends one file in, waits, and shows Apple's log if it has anything to say.
# Asks Apple for the list of earlier files, only to see that the key is right and
# Apple can be reached before anything is signed.
try_notary_key() {
  xcrun notarytool history --key "$notary_key" --key-id "$notary_key_id" --issuer "$notary_issuer" --output-format json > /dev/null
}

# notarytool can end with 0 for a file Apple refused, so the status decides.
notarize() {
  local f="$1" id status issues
  local key=( --key "$notary_key" --key-id "$notary_key_id" --issuer "$notary_issuer" )
  rm -f "$work/notary.json" "$work/notary-log.json"
  echo "notarizing $(basename "$f") ..."
  xcrun notarytool submit "$f" "${key[@]}" --wait --timeout "$notary_timeout" --no-progress --output-format json > "$work/notary.json"
  id="$(plutil -extract id raw -o - "$work/notary.json" 2>/dev/null)" || id=""
  status="$(plutil -extract status raw -o - "$work/notary.json" 2>/dev/null)" || status=""
  echo "Apple's answer for $(basename "$f"): ${status:-none} (submission ${id:-unknown})"
  if [ -n "$id" ] && xcrun notarytool log "$id" "${key[@]}" "$work/notary-log.json" >/dev/null 2>&1; then
    issues="$(plutil -extract issues json -o - "$work/notary-log.json" 2>/dev/null)" || issues=""
    if [ "$status" != Accepted ] || [ -n "$issues" ]; then cat "$work/notary-log.json"; echo; fi
  fi
  [ "$status" != Accepted ] || return 0
  cat "$work/notary.json"; echo
  case "$status" in
    Invalid|Rejected) die "Apple refused $(basename "$f")";;
  esac
  [ -z "$id" ] || die "no answer from Apple about $(basename "$f") yet, which is no refusal. Nothing is kept from this run. Once \"xcrun notarytool history\" shows an answer for $id, start again from the beginning"
  die "notarytool gave no result for $(basename "$f"), and it may not have reached Apple. What notarytool said is above"
}

sign_image() {
  local in="$1" name root mnt item app apps=0 volume
  name="$(basename "$in")"; root="$work/root.$name"; mnt="$work/mnt"
  mkdir "$root" || die "can't make $root"
  open_image "$in" "$mnt" || die "can't open $in"
  volume="$(diskutil info "$mnt" | sed -n 's/^ *Volume Name: *//p')"
  # Finder's own folders (.fseventsd, .Trashes) don't belong in the new image.
  while IFS= read -r -d '' item; do
    ditto "$item" "$root/$(basename "$item")" || die "can't copy $item"
  done < <(find "$mnt" -mindepth 1 -maxdepth 1 ! -name '.*' ! -type l -print0)
  while IFS= read -r -d '' item; do
    cp -RP "$item" "$root/" || die "can't copy the link $item"
  done < <(find "$mnt" -mindepth 1 -maxdepth 1 ! -name '.*' -type l -print0)
  close_image "$mnt" || die "can't close $in"
  while IFS= read -r -d '' app; do
    apps=$((apps+1)); sign_app "$app"; verify_app "$app"
  done < <(find "$root" -mindepth 1 -maxdepth 1 -name '*.app' -type d -print0)
  [ "$apps" -gt 0 ] || die "no app in $in"
  [ "$(find "$root" -name '*.app' -type d | wc -l)" -eq "$apps" ] || die "$in has an app in a folder; this script signs only those at the top"

  # hdiutil sometimes says "Resource busy" on a build machine.
  retry 5 10 hdiutil create -volname "${volume:-Revere}" -srcfolder "$root" -ov -format UDBZ -quiet "$out/$name" || die "couldn't make $name"
  sign_one "$out/$name" --identifier "com.revere.image" || die "couldn't sign $name"
  verify_file "$out/$name" image || exit 1
}

finish_image() {  # $1 = an image in $out, signed
  local name="$1" mnt="$work/mnt" app apps
  if [ -n "$notary_key" ]; then
    notarize "$out/$name"
    # The ticket can take a moment to appear after "Accepted".
    retry 6 20 xcrun stapler staple -q "$out/$name" || die "couldn't put Apple's ticket on $name"
    xcrun stapler validate "$out/$name" || die "Apple's ticket isn't on $name"
  fi
  # The image is what people get, so look at the apps in it once more.
  open_image "$out/$name" "$mnt" || die "can't open the new $name"
  apps="$(find "$work/root.$name" -mindepth 1 -maxdepth 1 -name '*.app' -type d | wc -l)"
  while IFS= read -r -d '' app; do apps=$((apps-1)); verify_app "$app"; done < <(find "$mnt" -mindepth 1 -maxdepth 1 -name '*.app' -type d -print0)
  [ "$apps" -eq 0 ] || die "the new $name doesn't have the same apps as the old one"
  close_image "$mnt" || die "can't close the new $name"
}

sign_plugin() {
  local in="$1" name; name="$(basename "$in")"
  is_macho "$in" && ! is_program "$in" || die "$in isn't a macOS library"
  cp "$in" "$out/$name" && chmod u+w "$out/$name" && xattr -c "$out/$name" || die "can't copy $in"
  sign_one "$out/$name" --identifier "com.revere.plugin" || die "couldn't sign $name"
  verify_file "$out/$name" library || exit 1
  codesign --verify --strict --verbose=1 "$out/$name" || die "$name isn't signed as it should be"
}

cmd_sign() {
  local files=() plugins=() images=() f names final notary=0 app_only=0
  while [ $# -gt 0 ]; do
    case "$1" in
      --identity) identity="${2:-}"; shift 2 || usage;;
      --out) out="${2:-}"; out="${out%"${out##*[!/]}"}"; shift 2 || usage;;   # without a slash at the end
      --keychain) keychain="${2:-}"; [ -f "$keychain" ] || die "the keychain \"$keychain\" isn't there"; shift 2;;
      --notary-key) notary=1; notary_key="${2:-}"; shift 2 || usage;;
      --notary-key-id) notary=1; notary_key_id="${2:-}"; shift 2 || usage;;
      --notary-issuer) notary=1; notary_issuer="${2:-}"; shift 2 || usage;;
      --notary-timeout) notary_timeout="${2:-}"; shift 2 || usage;;
      --entitlement) entitlements="$entitlements ${2:-}"; shift 2 || usage;;
      -*) echo "unknown option $1" >&2; usage;;
      *) files+=( "${1%/}" ); shift;;
    esac
  done
  [ -n "$identity" ] && [ -n "$out" ] && [ ${#files[@]} -gt 0 ] || usage
  [ ! -e "$out" ] && [ ! -e "$out.unfinished" ] || die "$out or $out.unfinished is there already; name a new folder"
  # Asked for but empty, from a variable that isn't set, must not mean "don't".
  if [ "$notary" -eq 1 ]; then
    [ "$identity" != "-" ] || die "Apple notarizes nothing that's signed without a certificate"
    [ -f "$notary_key" ] && [ -n "$notary_key_id" ] && [ -n "$notary_issuer" ] || die "notarizing needs --notary-key (a file), --notary-key-id and --notary-issuer"
  fi
  for f in "${files[@]}"; do
    [ -e "$f" ] || die "$f isn't there"
    case "$f" in *.dmg|*.app|*.dylib) ;; *) die "$f is neither an image, an app nor a plugin";; esac
  done
  names="$(for f in "${files[@]}"; do basename "$f"; done | sort | uniq -d)"
  [ -z "$names" ] || die "two files are called $names"

  if [ "$identity" = "-" ]; then
    entitlements="$entitlements com.apple.security.cs.disable-library-validation"
  else
    [[ "$identity" =~ ^Developer\ ID\ Application:\ .+\ \(([A-Z0-9]{10})\)$ ]] || die "the identity must be a certificate's full name, \"Developer ID Application: <name> (<team>)\""
    team="${BASH_REMATCH[1]}"
    [ "$(security find-identity -v -p codesigning ${keychain:+"$keychain"} | grep -cF "\"$identity\"")" -eq 1 ] || die "the keychain doesn't have exactly one valid \"$identity\""
  fi

  work="$(mktemp -d "${TMPDIR:-/tmp}/apple_sign.XXXXXX")" || die "no temporary folder"
  final="$out"; out="$work/out"
  mkdir "$out" && mkdir -p "$(dirname "$final")" || die "can't make $final"
  write_entitlements "$work/entitlements.plist" || die "couldn't write the entitlements"
  echo "identity: $identity; entitlements:${entitlements:- none}"
  # One small file first, tried once: if macOS asks for the key, it asks now, and
  # a "Deny" ends it here instead of coming up again for every file.
  echo "a try" > "$work/try"
  codesign --force --sign "$identity" ${keychain:+--keychain "$keychain"} "$work/try" || die "the key of \"$identity\" can't be used"
  [ -z "$notary_key" ] || retry 3 20 try_notary_key || die "Apple can't be reached, or doesn't take this notary key. What notarytool said is above"

  for f in "${files[@]}"; do
    case "$f" in
      *.dylib) sign_plugin "$f"; plugins+=( "$(basename "$f")" );;
      *.app)
        app_only=1
        ditto "$f" "$out/$(basename "$f")" || die "can't copy $f"
        sign_app "$out/$(basename "$f")"; verify_app "$out/$(basename "$f")";;
      *.dmg) sign_image "$f"; images+=( "$(basename "$f")" );;
    esac
  done
  # From here on the certificate isn't needed any more, however long Apple takes.
  for f in ${images[@]+"${images[@]}"}; do finish_image "$f"; done
  # A plugin can't carry a ticket. Notarizing makes its checksum known to Apple,
  # which is what a Mac asks for if the file is ever marked as downloaded.
  if [ -n "$notary_key" ] && [ ${#plugins[@]} -gt 0 ]; then
    (cd "$out" && zip -q -X "$work/plugins.zip" "${plugins[@]}") || die "couldn't pack the plugins"
    notarize "$work/plugins.zip"
  fi
  # To another disk mv copies, which takes a while; the name says so until it's done.
  mv "$out" "$final.unfinished" && mv "$final.unfinished" "$final" || die "can't move the signed files to $final"
  (cd "$final" && find . -mindepth 1 -maxdepth 1 -type f -exec shasum -a 256 {} +)
  if [ -z "$notary_key" ]; then echo "signed, NOT notarized, in $final"
  elif [ "$app_only" -eq 1 ]; then echo "signed, in $final; images and plugins are notarized, apps by themselves are NOT"
  else echo "signed and notarized, in $final"; fi
}

# ---------------------------------------------------------------- check

check_app() {  # $1 = .app, $2 = adhoc 0|1, $3 = start 0|1
  local app="$1" main host archs verdict said
  main="$(main_program "$app")" || { echo "::error::$app has no program" >&2; return 1; }
  codesign --verify --deep --strict --verbose=1 "$app" || return 1
  if [ "$2" -eq 0 ]; then
    verdict="$(spctl --assess --type execute --verbose=2 "$app" 2>&1)"
    echo "$verdict"
    grep -qx 'source=Notarized Developer ID' <<< "$verdict" || { echo "::error::macOS doesn't accept $(basename "$app") as notarized" >&2; return 1; }
  fi
  # Only the recorder has --version. Vision would open its window.
  [ "$3" -eq 1 ] && [ "$(basename "$main")" = revere ] || return 0
  host="$(uname -m)"; archs="$(lipo -archs "$main")"
  case " $archs " in
    *" $host "*) ;;
    *) echo "not started: it's for $archs, and this Mac is $host"; return 0;;
  esac
  # macOS has no timeout command. The first start of a new program can take a
  # minute, while macOS looks at it.
  said="$(perl -e 'alarm 300; exec { $ARGV[0] } @ARGV or die "$!\n"' "$main" --version 2>&1)" && grep -qE '[0-9]+\.[0-9]+' <<< "$said" \
    || { echo "$said" >&2; echo "::error::$(basename "$main") --version didn't work" >&2; return 1; }
  echo "$(basename "$main") starts: $said"
}

check_plugin() {  # $1 = .dylib, $2 = adhoc 0|1
  local said
  codesign --verify --strict --verbose=1 "$1" || return 1
  [ "$2" -eq 0 ] || return 0
  said="$(codesign -dvvv "$1" 2>&1)"
  grep -E '^(Authority=Developer ID Application: |TeamIdentifier=|Timestamp=)' <<< "$said"
  grep -q '^Authority=Developer ID Application: ' <<< "$said" && grep -q '^Timestamp=' <<< "$said" || { echo "::error::$1 has no Developer ID signature with a timestamp" >&2; return 1; }
  # A library can't carry a ticket, so this asks Apple.
  codesign --verify --strict -R=notarized --check-notarization "$1" || { echo "::error::Apple doesn't know $(basename "$1") as notarized" >&2; return 1; }
}

cmd_check() {
  local adhoc=0 start=1 files=() f app mnt verdict bad=0 apps
  while [ $# -gt 0 ]; do
    case "$1" in
      --adhoc) adhoc=1; shift;;
      --no-start) start=0; shift;;
      -*) echo "unknown option $1" >&2; usage;;
      *) files+=( "${1%/}" ); shift;;
    esac
  done
  [ ${#files[@]} -gt 0 ] || usage
  work="$(mktemp -d "${TMPDIR:-/tmp}/apple_sign.XXXXXX")" || die "no temporary folder"
  mnt="$work/mnt"
  for f in "${files[@]}"; do
    [ -e "$f" ] || die "$f isn't there"
    echo "=== $f"
    case "$f" in
      *.app) check_app "$f" "$adhoc" "$start" || bad=1;;
      *.dmg)
        codesign --verify --strict --verbose=1 "$f" || bad=1
        if [ "$adhoc" -eq 0 ]; then
          xcrun stapler validate "$f" || bad=1
          verdict="$(spctl --assess --type open --context context:primary-signature --verbose=2 "$f" 2>&1)"
          echo "$verdict"
          grep -qx 'source=Notarized Developer ID' <<< "$verdict" || { echo "::error::macOS doesn't accept $f as notarized" >&2; bad=1; }
        fi
        open_image "$f" "$mnt" || die "can't open $f"
        apps=0
        while IFS= read -r -d '' app; do apps=$((apps+1)); check_app "$app" "$adhoc" "$start" || bad=1; done < <(find "$mnt" -mindepth 1 -maxdepth 1 -name '*.app' -type d -print0)
        [ "$apps" -gt 0 ] || { echo "::error::no app in $f" >&2; bad=1; }
        close_image "$mnt" || die "can't close $f";;
      *.dylib) check_plugin "$f" "$adhoc" || bad=1;;
      *) die "$f is neither an image, an app nor a plugin";;
    esac
  done
  [ "$bad" -eq 0 ] || exit 1
  if [ "$adhoc" -eq 1 ]; then echo "fine for a try, but signed without a certificate: not for anybody else"; else echo "all good"; fi
}

cmd="${1:-}"; [ $# -eq 0 ] || shift
case "$cmd" in
  sign) cmd_sign "$@";;
  check) cmd_check "$@";;
  *) usage;;
esac
