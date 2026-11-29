// Platform package staging and replacement for the Nightly updater.
#pragma once

#include <filesystem>
#include <string>

struct ATNightlyTarget {
	const char* asset = nullptr;
	std::filesystem::path installPath;
};

ATNightlyTarget ATNightlyFindTarget();
std::string ATNightlyInstall(const ATNightlyTarget& target,
	const std::filesystem::path& staged, const std::filesystem::path& report,
	const char* commit);
