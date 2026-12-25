#!/usr/bin/env bash
# Install Altirra's libretro core and core-info metadata into RetroArch.

set -euo pipefail

die() { echo "error: $*" >&2; exit 1; }
warn() { echo "[warn] $*" >&2; }
info() { echo "[info] $*"; }
ok() { echo "[ok] $*"; }

need_value() {
	[ $# -gt 1 ] || die "$1 requires a value"
	[ -n "$2" ] || die "$1 requires a non-empty value"
	printf '%s\n' "$2"
}

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
CORE=""
INFO_FILE="$SCRIPT_DIR/altirra_libretro.info"
CFG=""
CONFIG_DIR=""
CORE_DIR_OVERRIDE=""
INFO_DIR_OVERRIDE=""
DRY_RUN=0

case "$(uname -s)" in
	Linux*) CORE="$SCRIPT_DIR/altirra_libretro.so" ;;
	Darwin*) CORE="$SCRIPT_DIR/altirra_libretro.dylib" ;;
	MINGW*|MSYS*|CYGWIN*) CORE="$SCRIPT_DIR/altirra_libretro.dll" ;;
	*) die "unsupported platform: $(uname -s)" ;;
esac

usage() {
	cat <<USAGE
Usage: $(basename "$0") [options]

Options:
  --config FILE       Use a specific retroarch.cfg.
  --config-dir DIR    Use DIR/retroarch.cfg.
  --cores-dir DIR     Install the core into this directory.
  --info-dir DIR      Install altirra_libretro.info into this directory.
  --core FILE         Use a specific altirra_libretro shared library.
  --info FILE         Use a specific altirra_libretro.info file.
  --dry-run           Show what would be changed without writing files.
  -h, --help          Show this help.

The script reads RetroArch's configured libretro_directory and
libretro_info_path from retroarch.cfg. Missing, default or package-managed
paths are redirected to cores/ or info/ next to the config. The original
config is backed up as retroarch.cfg.bak. Explicit directory overrides copy
the files without changing the corresponding configuration entries.
USAGE
}

while [ $# -gt 0 ]; do
	case "$1" in
		--config) CFG="$(need_value "$@")"; shift ;;
		--config-dir) CONFIG_DIR="$(need_value "$@")"; shift ;;
		--cores-dir) CORE_DIR_OVERRIDE="$(need_value "$@")"; shift ;;
		--info-dir) INFO_DIR_OVERRIDE="$(need_value "$@")"; shift ;;
		--core) CORE="$(need_value "$@")"; shift ;;
		--info) INFO_FILE="$(need_value "$@")"; shift ;;
		--dry-run) DRY_RUN=1 ;;
		--help|-h) usage; exit 0 ;;
		*) die "unknown argument: $1" ;;
	esac
	shift
done

[ -f "$CORE" ] || die "core not found: $CORE"
[ -f "$INFO_FILE" ] || die "core info not found: $INFO_FILE"

expand_path() {
	local p="$1"
	case "$p" in
		\~) printf '%s\n' "$HOME" ;;
		\~/*) printf '%s/%s\n' "$HOME" "${p#\~/}" ;;
		\$HOME) printf '%s\n' "$HOME" ;;
		\$HOME/*) printf '%s/%s\n' "$HOME" "${p#\$HOME/}" ;;
		*) printf '%s\n' "$p" ;;
	esac
}

add_cfg_candidate() {
	local path="$1"
	[ -n "$path" ] || return 0
	path="$(expand_path "$path")"
	for existing in "${CFG_CANDIDATES[@]:-}"; do
		[ "$existing" = "$path" ] && return 0
	done
	CFG_CANDIDATES+=("$path")
}

find_retroarch_config() {
	CFG_CANDIDATES=()

	[ -n "${RETROARCH_CONFIG:-}" ] && add_cfg_candidate "$RETROARCH_CONFIG"
	[ -n "${XDG_CONFIG_HOME:-}" ] && add_cfg_candidate "$XDG_CONFIG_HOME/retroarch/retroarch.cfg"
	add_cfg_candidate "$HOME/.config/retroarch/retroarch.cfg"
	add_cfg_candidate "$HOME/.var/app/org.libretro.RetroArch/config/retroarch/retroarch.cfg"
	add_cfg_candidate "$HOME/snap/retroarch/current/.config/retroarch/retroarch.cfg"
	add_cfg_candidate "$HOME/snap/retroarch/common/.config/retroarch/retroarch.cfg"
	add_cfg_candidate "$HOME/.local/share/Steam/steamapps/common/RetroArch/retroarch.cfg"
	add_cfg_candidate "$HOME/.steam/steam/steamapps/common/RetroArch/retroarch.cfg"
	add_cfg_candidate "$HOME/Library/Application Support/RetroArch/retroarch.cfg"
	add_cfg_candidate "$HOME/Library/Application Support/RetroArch/config/retroarch.cfg"

	for candidate in "${CFG_CANDIDATES[@]}"; do
		if [ -f "$candidate" ]; then
			printf '%s\n' "$candidate"
			return 0
		fi
	done

	return 1
}

if [ -n "$CONFIG_DIR" ]; then
	CFG="$(expand_path "$CONFIG_DIR")/retroarch.cfg"
elif [ -n "$CFG" ]; then
	CFG="$(expand_path "$CFG")"
else
	CFG="$(find_retroarch_config)" \
		|| die "retroarch.cfg not found; pass --config /path/to/retroarch.cfg"
fi

[ -f "$CFG" ] || die "retroarch.cfg not found: $CFG"
CONFIG_DIR="$(cd "$(dirname "$CFG")" && pwd)"

read_cfg_path() {
	local key="$1"
	sed -n "s/^[[:space:]]*${key}[[:space:]]*=[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p" "$CFG" | tail -1
}

resolve_cfg_path() {
	local path="$1"
	case "$path" in
		""|default) return 0 ;;
		:*)
			# RetroArch's colon prefix denotes the application directory.
			# Portable builds normally keep retroarch.cfg beside the binary.
			if [ -f "$CONFIG_DIR/retroarch.exe" ] || [ -f "$CONFIG_DIR/retroarch" ]; then
				path="${path#:}"
				path="${path#/}"
				printf '%s/%s\n' "$CONFIG_DIR" "${path#\\}"
			else
				die "Cannot resolve application path $path; pass --cores-dir or --info-dir"
			fi ;;
		*) expand_path "$path" ;;
	esac
}

run_cmd() {
	if [ "$DRY_RUN" = "1" ]; then
		printf '[dry-run]'
		printf ' %q' "$@"
		printf '\n'
	else
		"$@"
	fi
}

update_config() {
	[ -n "$NEW_CORE_DIR$NEW_INFO_DIR" ] || return 0
	if [ "$DRY_RUN" = "1" ]; then
		info "Would back up and update $CFG"
		[ -z "$NEW_CORE_DIR" ] || info "Would set libretro_directory to $NEW_CORE_DIR"
		[ -z "$NEW_INFO_DIR" ] || info "Would set libretro_info_path to $NEW_INFO_DIR"
		return 0
	fi

	# Apply both changes together so .bak always contains the original
	# configuration, even if both directories needed to move.
	local tmp
	tmp=$(mktemp "${CFG}.tmp.XXXXXX")
	NEW_CORE_DIR="$NEW_CORE_DIR" NEW_INFO_DIR="$NEW_INFO_DIR" awk '
		BEGIN {
			cores = ENVIRON["NEW_CORE_DIR"]
			info = ENVIRON["NEW_INFO_DIR"]
		}
		cores && /^[[:space:]]*libretro_directory[[:space:]]*=/ { next }
		info && /^[[:space:]]*libretro_info_path[[:space:]]*=/ { next }
		{ print }
		END {
			if (cores) print "libretro_directory = \"" cores "\""
			if (info) print "libretro_info_path = \"" info "\""
		}
	' "$CFG" > "$tmp" && cp -p "$CFG" "${CFG}.bak" && mv "$tmp" "$CFG" || {
		rm -f "$tmp"
		die "Cannot update $CFG"
	}
}

path_is_package_managed() {
	local raw="$1"
	local expanded="$2"

	case "$raw" in
		/app/*|/snap/*|/usr/*|/opt/*|/nix/store/*) return 0 ;;
	esac

	case "$expanded" in
		/app/*|/snap/*|/usr/*|/opt/*|/nix/store/*|/tmp/.mount_*) return 0 ;;
	esac

	return 1
}

path_is_existing_unusable_dir() {
	local path="$1"

	[ -e "$path" ] || return 1
	[ -d "$path" ] && [ -w "$path" ] && return 1
	return 0
}

copy_existing_info_files() {
	local old_raw="$1"
	local old_expanded="$2"
	local target="$3"

	# Read the application files on the host. Running RetroArch's shell
	# with its own XDG_CONFIG_HOME would write to the wrong profile when
	# --config selects a different location.
	if [[ "$old_raw" == /app/* ]] && command -v flatpak >/dev/null 2>&1; then
		local location
		if location=$(flatpak info --show-location org.libretro.RetroArch 2>/dev/null); then
			old_expanded="$location/files/${old_raw#/app/}"
		fi
	fi

	if [ -d "$old_expanded" ]; then
		info "Copying existing core-info files from: $old_expanded"
		if [ "$DRY_RUN" = "1" ]; then
			info "Would copy: $old_expanded/*.info -> $target/"
		else
			find "$old_expanded" -maxdepth 1 -type f -name '*.info' \
				-exec cp -n {} "$target/" \; 2>/dev/null || true
		fi
	fi
}

NEW_CORE_DIR=""
NEW_INFO_DIR=""
CORE_DIR="$(expand_path "$CORE_DIR_OVERRIDE")"
INFO_DIR="$(expand_path "$INFO_DIR_OVERRIDE")"

if [ -z "$CORE_DIR" ]; then
	CORE_DIR_RAW="$(read_cfg_path libretro_directory)"
	CORE_DIR="$(resolve_cfg_path "$CORE_DIR_RAW")"
	if [ -z "$CORE_DIR" ] || path_is_package_managed "$CORE_DIR_RAW" "$CORE_DIR" \
		|| path_is_existing_unusable_dir "$CORE_DIR"; then
		NEW_CORE_DIR="$CONFIG_DIR/cores"
		if [ -n "$CORE_DIR" ] && [ "$CORE_DIR" != "$NEW_CORE_DIR" ]; then
			warn "Switching cores to $NEW_CORE_DIR may hide cores in $CORE_DIR"
		fi
		CORE_DIR="$NEW_CORE_DIR"
	fi
fi

if [ -z "$INFO_DIR" ]; then
	INFO_DIR_RAW="$(read_cfg_path libretro_info_path)"
	INFO_DIR="$(resolve_cfg_path "$INFO_DIR_RAW")"
	if [ -z "$INFO_DIR" ] || path_is_package_managed "$INFO_DIR_RAW" "$INFO_DIR" \
		|| path_is_existing_unusable_dir "$INFO_DIR"; then
		NEW_INFO_DIR="$CONFIG_DIR/info"
		run_cmd mkdir -p "$NEW_INFO_DIR"
		copy_existing_info_files "$INFO_DIR_RAW" "$INFO_DIR" "$NEW_INFO_DIR"
		INFO_DIR="$NEW_INFO_DIR"
	fi
fi

run_cmd mkdir -p "$CORE_DIR" "$INFO_DIR"
run_cmd cp "$CORE" "$CORE_DIR/"
run_cmd cp "$INFO_FILE" "$INFO_DIR/altirra_libretro.info"
update_config

ok "RetroArch config:     $CFG"
ok "Installed core:       $CORE_DIR/$(basename "$CORE")"
ok "Installed core info:  $INFO_DIR/altirra_libretro.info"
info "Restart RetroArch before loading the core."
