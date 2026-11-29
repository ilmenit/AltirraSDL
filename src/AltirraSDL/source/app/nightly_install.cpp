#include <stdafx.h>

#include "nightly_install.h"

#include <SDL3/SDL.h>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

#if defined(_WIN32)
	#include <windows.h>
#elif !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
	#include <unistd.h>
	#ifdef __APPLE__
		#include <mach-o/dyld.h>
	#endif
#endif

#ifdef __ANDROID__
	#include "android_platform.h"
#endif

namespace fs = std::filesystem;

namespace {

[[maybe_unused]] fs::path ExistingPath(const fs::path& path) {
	std::error_code error;
	auto resolved = fs::canonical(path, error);
	return error ? fs::path() : resolved;
}

#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
bool RunInstaller(const char* const* arguments, SDL_Environment* environment = nullptr) {
	const auto properties = SDL_CreateProperties();
	if (!properties)
		return false;
	const bool ok = SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER,
			const_cast<char**>(arguments))
		&& SDL_SetBooleanProperty(properties, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true)
		&& (!environment || SDL_SetPointerProperty(properties,
			SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, environment));
	auto* process = ok ? SDL_CreateProcessWithProperties(properties) : nullptr;
	SDL_DestroyProperties(properties);
	if (!process)
		return false;
	SDL_DestroyProcess(process);
	return true;
}
#endif

#ifdef _WIN32
const char kWindowsInstaller[] = R"ps(
$parent = [int]$env:ALTIRRASDL_UPDATE_PARENT
$package = $env:ALTIRRASDL_UPDATE_PACKAGE
$program = $env:ALTIRRASDL_UPDATE_PROGRAM
$report = $env:ALTIRRASDL_UPDATE_REPORT
$commit = $env:ALTIRRASDL_UPDATE_COMMIT
$ErrorActionPreference = 'Stop'
$stage = [IO.Path]::GetDirectoryName($package)
$files = [IO.Path]::Combine($stage, 'new')
$backup = [IO.Path]::Combine($stage, 'old')
$root = [IO.Path]::GetDirectoryName($program)
$ready = [IO.Path]::Combine($stage, 'ready')
$applied = [Collections.Generic.List[object]]::new()
$oldProcess = Get-Process -Id $parent -ErrorAction SilentlyContinue
$updateLock = $null
try {
    if ($oldProcess -and !$oldProcess.WaitForExit(60000)) {
        throw 'Altirra is still shutting down. Try again after reopening it.'
    }
    $lockPath = [IO.Path]::Combine($root, '.altirrasdl-update.lock')
    $updateLock = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($package, $files)
    if (!(Test-Path -LiteralPath ([IO.Path]::Combine($files, 'AltirraSDL.exe')) -PathType Leaf)) {
        throw 'The update did not contain AltirraSDL.exe.'
    }

    $incoming = Get-ChildItem -LiteralPath $files -Recurse -File |
        Sort-Object @{Expression = { $_.Name -eq 'AltirraSDL.exe' }}

    foreach ($file in $incoming) {
        $relative = $file.FullName.Substring($files.Length + 1)
        $leaf = $relative.Split([IO.Path]::DirectorySeparatorChar)[0]
        if ($leaf -notin @('AltirraSDL.exe','Copying','BUILD-INFO.txt',
                           'build-version.txt','fonts','extras')) {
            throw 'The update contains an unexpected install path.'
        }

        $dest = [IO.Path]::Combine($root, $relative)
        $dir = [IO.Path]::GetDirectoryName($dest)
        for ($check = $dest; $check.Length -gt $root.Length;
                $check = [IO.Path]::GetDirectoryName($check)) {
            $entry = Get-Item -LiteralPath $check -Force -ErrorAction SilentlyContinue
            if ($entry -and ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw 'An update destination is a link. Install this update manually.'
            }
        }

        [IO.Directory]::CreateDirectory($dir) | Out-Null
        $saved = [IO.Path]::Combine($backup, $relative)
        $exists = [IO.File]::Exists($dest)
        # Extras and fonts may have been customized. Add new files and
        # leave files already in those user-editable locations alone.
        if ($exists -and $leaf -in @('extras', 'fonts')) { continue }
        if ($exists) {
            [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($saved)) | Out-Null
            [IO.File]::Replace($file.FullName, $dest, $saved)
        } else {
            [IO.File]::Move($file.FullName, $dest)
        }
        $applied.Add(@{Dest = $dest; Saved = $saved; Existed = $exists})
    }
    # Start-Process takes a command-line string. The argument is an
    # absolute file path and cannot contain a quote on Windows.
    $newProcess = Start-Process -FilePath $program -WorkingDirectory $root `
        -ArgumentList ('"--nightly-ready=' + $ready + '"') -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(45)
    while (!$newProcess.HasExited -and [DateTime]::UtcNow -lt $deadline) {
        if ([IO.File]::Exists($ready) -and [IO.File]::ReadAllText($ready) -eq $commit) { break }
        Start-Sleep -Milliseconds 200
    }
    if ($newProcess.HasExited) { throw 'The new build exited before confirming startup.' }
    if (![IO.File]::Exists($ready) -or [IO.File]::ReadAllText($ready) -ne $commit) {
        [IO.File]::WriteAllText($report, "Nightly startup was not confirmed. The backup is in $backup.")
        exit 1
    }
    # Keep the last rollback next to the app. If retention fails, keep
    # this staging directory rather than deleting the only backup.
    try {
        $previous = [IO.Path]::Combine($root, '.altirrasdl-previous')
        if (Test-Path -LiteralPath $previous) {
            [IO.Directory]::Move($previous, [IO.Path]::Combine($stage, 'previous'))
        }
        if (Test-Path -LiteralPath $backup) { [IO.Directory]::Move($backup, $previous) }
        Remove-Item -LiteralPath $stage -Recurse -Force
    } catch {
        # The new app is already running.
    }
} catch {
    $problem = $_.Exception.Message
    for ($i = $applied.Count - 1; $i -ge 0; --$i) {
        $step = $applied[$i]
        try {
            if ($step.Existed) {
                # PowerShell would coerce $null to an empty string here.
                [IO.File]::Replace($step.Saved, $step.Dest, [NullString]::Value)
            } else {
                [IO.File]::Delete($step.Dest)
            }
        } catch {
            $problem += " Recovery files are in $backup."
        }
    }
    [IO.File]::WriteAllText($report, "Nightly update failed. $problem")
    if ($updateLock -and (!$oldProcess -or $oldProcess.HasExited)) {
        Start-Process -FilePath $program -WorkingDirectory $root
    }
    exit 1
} finally {
    if ($updateLock) { $updateLock.Dispose() }
}
)ps";

std::string EncodeWindowsInstaller() {
	std::vector<unsigned char> utf16;
	for (const unsigned char ch : std::string_view(kWindowsInstaller)) {
		utf16.push_back(ch);
		utf16.push_back(0);
	}
	const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string encoded;
	for (size_t i = 0; i < utf16.size(); i += 3) {
		const bool second = i + 1 < utf16.size();
		const bool third = i + 2 < utf16.size();
		const unsigned bits = (utf16[i] << 16)
			| (second ? utf16[i + 1] << 8 : 0) | (third ? utf16[i + 2] : 0);
		encoded += digits[bits >> 18];
		encoded += digits[(bits >> 12) & 63];
		encoded += second ? digits[(bits >> 6) & 63] : '=';
		encoded += third ? digits[bits & 63] : '=';
	}
	return encoded;
}
#elif !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
// Avoid a C block-comment opener in the shell source. MSVC can scan it
// even while skipping this branch of the preprocessor conditional.
const char kPosixInstaller[] = R"sh(
set -eu
parent=$1
package=$2
target=$3
report=$4
platform=$5
commit=$6
stage=$(/usr/bin/dirname "$package")
backup="$stage/previous"
ready="$stage/ready"
retained="$target.altirrasdl-previous"
message="Nightly update failed. The previous version is still available."
retain_previous() {
    if [ -e "$retained" ]; then /bin/mv "$retained" "$stage/older" || return; fi
    if /bin/mv "$backup" "$retained"; then /bin/rm -rf "$stage"; fi
}
launch() {
    if [ "$platform" = mac ]; then
        /usr/bin/open -n "$target"
    else
        "$target" >/dev/null 2>&1 &
    fi
}
start_candidate() {
    if [ "$platform" = mac ]; then
        /usr/bin/open -n -W "$target" --args "--nightly-ready=$ready" &
    else
        "$target" "--nightly-ready=$ready" >/dev/null 2>&1 &
    fi
    candidate=$!
    attempt=0
    while kill -0 "$candidate" 2>/dev/null; do
        if [ -f "$ready" ] && [ "$(/bin/cat "$ready")" = "$commit" ]; then
            return 0
        fi
        if [ "$attempt" -ge 45 ]; then
            printf '%s\n' "Nightly startup was not confirmed. The backup is in $backup." > "$report"
            exit 1
        fi
        attempt=$((attempt+1))
        /bin/sleep 1
    done
    wait "$candidate" || true
    message="The new Nightly exited during startup. Altirra restored the previous build."
    return 1
}
attempt=0
while kill -0 "$parent" 2>/dev/null; do
    if [ "$attempt" -ge 60 ]; then
        printf '%s\n' 'Nightly update is waiting for Altirra to close. Try again.' > "$report"
        exit 1
    fi
    attempt=$((attempt+1))
    /bin/sleep 1
done
lock="$target.altirrasdl-update-lock"
if ! /bin/mkdir "$lock"; then
    printf '%s\n' 'Altirra could not lock its installation for updating.' > "$report"
    exit 1
fi
trap '/bin/rmdir "$lock"' EXIT
if [ "$platform" = mac ]; then
    if /usr/bin/ditto -x -k "$package" "$stage/new" &&
        [ -x "$stage/new/AltirraSDL.app/Contents/MacOS/AltirraSDL" ] &&
        /usr/bin/codesign --verify --deep --strict "$stage/new/AltirraSDL.app" &&
        /bin/mv "$target" "$backup"; then
        if /bin/mv "$stage/new/AltirraSDL.app" "$target" && start_candidate; then
            retain_previous
            exit 0
        fi
        if { [ ! -e "$target" ] || /bin/mv "$target" "$stage/failed"; } &&
            [ ! -e "$target" ] && /bin/mv "$backup" "$target"; then
            :
        else
            printf '%s\n' "Nightly update failed. Restore $backup." > "$report"
            exit 1
        fi
    fi
else
    if /bin/chmod --reference="$target" "$package" &&
        /bin/chmod a-s "$package" &&
        { /bin/ln "$target" "$backup" || /bin/cp -p "$target" "$backup"; } &&
        /bin/mv -f "$package" "$target"; then
        if start_candidate; then
            retain_previous
            exit 0
        fi
        if ! /bin/mv -f "$backup" "$target"; then
            printf '%s\n' "Nightly update failed. Restore $backup." > "$report"
            exit 1
        fi
    fi
fi
printf '%s\n' "$message" > "$report" || true
launch || true
)sh";
#endif

} // namespace

ATNightlyTarget ATNightlyFindTarget() {
	ATNightlyTarget target;
#if defined(__EMSCRIPTEN__)
	target.asset = "nightly-update.txt";
#elif defined(__ANDROID__)
	#if defined(__aarch64__)
		target.asset = "AltirraSDL-nightly-android-arm64-v8a.apk";
	#elif defined(__arm__)
		target.asset = "AltirraSDL-nightly-android-armeabi-v7a.apk";
	#endif
#elif defined(_WIN32)
	#if defined(_M_X64) || defined(__x86_64__)
		target.asset = "AltirraSDL-nightly-windows-x86_64.zip";
		std::wstring name(32768, L'\0');
		const auto n = GetModuleFileNameW(nullptr, name.data(), (DWORD)name.size());
		if (n && n < name.size()) {
			name.resize(n);
			auto path = ExistingPath(name);
			std::error_code error;
			if (path.filename() == L"AltirraSDL.exe" &&
				fs::is_regular_file(path.parent_path() / L"build-version.txt", error))
				target.installPath = std::move(path);
		}
	#endif
#elif defined(__APPLE__)
	#if defined(__aarch64__) || defined(__arm64__)
		target.asset = "AltirraSDL-nightly-macos-arm64.zip";
	#else
		target.asset = "AltirraSDL-nightly-macos-x86_64.zip";
	#endif
	char name[4096];
	uint32_t size = sizeof name;
	if (_NSGetExecutablePath(name, &size) == 0) {
		auto path = ExistingPath(fs::path(name)).parent_path()
			.parent_path().parent_path();
		if (path.extension() == ".app" && path.string().find("/AppTranslocation/") == std::string::npos)
			target.installPath = std::move(path);
	}
#else
	#if defined(__x86_64__)
		target.asset = "AltirraSDL-nightly-linux-x86_64.AppImage";
	#elif defined(__aarch64__)
		target.asset = "AltirraSDL-nightly-linux-aarch64.AppImage";
	#endif
	const char* file = SDL_getenv("APPIMAGE");
	const char* directory = SDL_getenv("APPDIR");
	const auto program = ExistingPath("/proc/self/exe");
	if (file && directory && !program.empty() && program ==
		ExistingPath(fs::path(directory) / "usr/bin/AltirraSDL")) {
		auto path = ExistingPath(fs::path(file));
		std::ifstream image(path, std::ios::binary);
		char header[11] = {};
		if (image.read(header, sizeof header) && !memcmp(header, "\177ELF", 4) &&
			!memcmp(header + 8, "AI\2", 3))
			target.installPath = std::move(path);
	}
#endif
	return target;
}

std::string ATNightlyInstall(const ATNightlyTarget& target,
	const fs::path& staged, const fs::path& report, const char* commit)
{
#if defined(__ANDROID__)
	return ATAndroid_InstallNightly(staged.c_str()) ? "" :
		"Could not open the APK. Allow installation from Altirra in Android settings, then try again.";
#elif defined(__EMSCRIPTEN__)
	return "Use the browser reload action to install this update.";
#else
	const auto package = staged.u8string();
	const auto destination = target.installPath.u8string();
	const auto status = report.u8string();
	const auto u8Package = reinterpret_cast<const char*>(package.c_str());
	const auto u8Destination = reinterpret_cast<const char*>(destination.c_str());
	const auto u8Status = reinterpret_cast<const char*>(status.c_str());
	#ifdef _WIN32
		wchar_t systemPath[MAX_PATH];
		if (!GetSystemDirectoryW(systemPath, MAX_PATH))
			return "Could not locate Windows PowerShell.";
		const auto helper = (fs::path(systemPath) /
			L"WindowsPowerShell/v1.0/powershell.exe").u8string();
		const auto parent = std::to_string(GetCurrentProcessId());
		const auto command = EncodeWindowsInstaller();
		const char* arguments[] = {reinterpret_cast<const char*>(helper.c_str()),
			"-NoProfile", "-NonInteractive", "-EncodedCommand", command.c_str(), nullptr};
		auto* environment = SDL_CreateEnvironment(true);
		if (!environment)
			return SDL_GetError();
		const bool started = SDL_SetEnvironmentVariable(environment, "ALTIRRASDL_UPDATE_PACKAGE", u8Package, true)
			&& SDL_SetEnvironmentVariable(environment, "ALTIRRASDL_UPDATE_PROGRAM", u8Destination, true)
			&& SDL_SetEnvironmentVariable(environment, "ALTIRRASDL_UPDATE_REPORT", u8Status, true)
			&& SDL_SetEnvironmentVariable(environment, "ALTIRRASDL_UPDATE_PARENT", parent.c_str(), true)
			&& SDL_SetEnvironmentVariable(environment, "ALTIRRASDL_UPDATE_COMMIT", commit, true)
			&& RunInstaller(arguments, environment);
		SDL_DestroyEnvironment(environment);
		if (!started)
			return SDL_GetError();
	#else
		const auto parent = std::to_string(getpid());
		#ifdef __APPLE__
			const char* platform = "mac";
		#else
			const char* platform = "linux";
		#endif
		const char* arguments[] = {"/bin/sh", "-c", kPosixInstaller,
			"altirrasdl-update", parent.c_str(), u8Package, u8Destination,
			u8Status, platform, commit, nullptr};
		auto* environment = SDL_CreateEnvironment(true);
		if (!environment)
			return SDL_GetError();
		for (const char* variable : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"})
			SDL_UnsetEnvironmentVariable(environment, variable);
#ifndef __APPLE__
		// Drop AppRun's mount-dependent prefixes while preserving the
		// user's original search paths for the new AppImage.
		if (const char* appdir = SDL_getenv("APPDIR")) {
			for (const char* variable : {"LD_LIBRARY_PATH", "XDG_DATA_DIRS"}) {
				if (const char* value = SDL_getenv(variable)) {
					std::string_view path(value);
					const std::string prefix = std::string(appdir) + "/";
					while (path.starts_with(prefix)) {
						const auto next = path.find(':');
						path = next == path.npos ? std::string_view() : path.substr(next + 1);
					}
					if (path.empty())
						SDL_UnsetEnvironmentVariable(environment, variable);
					else
						SDL_SetEnvironmentVariable(environment, variable, std::string(path).c_str(), true);
				}
			}
		}
#endif
		const bool started = RunInstaller(arguments, environment);
		SDL_DestroyEnvironment(environment);
		if (!started)
			return SDL_GetError();
	#endif
	return {};
#endif
}
