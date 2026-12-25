// On-demand, read-only views of the public FujiNet directories.
#pragma once
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace ATFujiNetDirectory {
enum class Kind { Games, Boards };
struct Entry {
	std::string name;
	std::string details;
};

std::vector<Entry> Parse(Kind kind, const std::string& data);

// One request at a time. Results are immutable once done is published.
struct Preview {
	explicit Preview(Kind kind);
	~Preview();
	const Kind kind;
	std::atomic<bool> cancel{false};
	std::atomic<bool> done{false};
	std::vector<Entry> entries;
	std::string error;
private:
	std::thread mWorker;
};
}
