// AltirraSDL extension. Directory data is display-only. The Atari clients
// remain responsible for selecting servers, connecting and signing in.
#include <stdafx.h>
#include "fujinet_directory.h"
#include "http_client.h"
#include <vd2/system/text.h>
#include <vd2/vdjson/jsonreader.h>
#include <vd2/vdjson/jsonvalue.h>
#include <algorithm>
#include <sstream>
#include <charconv>

namespace ATFujiNetDirectory {
namespace {
bool Printable(const std::string& s) {
	return !s.empty() && s.size() <= 128 &&
		std::none_of(s.begin(), s.end(), [](unsigned char c) {
			return c < 32 || c == 127;
		});
}
}

std::vector<Entry> Parse(Kind kind, const std::string& data) {
	std::vector<Entry> result;
	if (data.empty() || data.size() > 65536)
		return result;

	if (kind == Kind::Games) {
		// JSON equivalent of the Atari Lobby's binary ?bin=1 query.
		VDJSONDocument doc;
		VDJSONReader reader;
		if (!reader.Parse(data.data(), data.size(), doc) || !doc.Root().IsArray())
			return result;
		for (const auto& game : doc.Root().AsArray()) {
			if (!game.IsObject() || !game[L"g"].IsString() || !game[L"p"].IsInt())
				continue;
			const std::string name = VDTextWToU8(VDStringSpanW(game[L"g"].AsString())).c_str();
			const auto players = game[L"p"].AsInt64();
			if (Printable(name) && players >= 0)
				result.push_back({name, std::to_string(players)
					+ (players == 1 ? " player" : " players")});
			if (result.size() >= 128)
				break;
		}
	} else {
		// Match the pinned Atari BBS client's directory.c (cc65a935).
		// The client accepts short private lists and full public records.
		std::string rows(data);
		for (char& ch : rows)
			if (ch == '\r' || (unsigned char)ch == 0x9B)
				ch = '\n';
		std::istringstream input(rows);
		std::string line;
		while (result.size() < 32 && std::getline(input, line)) {
			if (line.empty() || line[0] == '#' || line.size() > 191)
				continue;
			std::istringstream row(line);
			std::string name, host, port;
			if (!std::getline(row, name, '|') || !std::getline(row, host, '|')
				|| !std::getline(row, port, '|') || port.empty()
				|| name.empty() || name.size() > 31 || host.empty() || host.size() > 95
				|| std::any_of(name.begin(), name.end(), [](unsigned char c) {
					return c < 32 || c > 126;
				}) || host.find_first_not_of(
					"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")
					!= std::string::npos)
				continue;
			if (!row.eof()) {
				std::string state, types;
				if (!std::getline(row, state, '|') || state != "active"
					|| !std::getline(row, types) || types.find('|') != std::string::npos)
					continue;
				for (char& c : types)
					if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
				if (("," + types + ",").find(",ATASCII,") == std::string::npos)
					continue;
			}
			unsigned number = 0;
			const auto end = port.data() + port.size();
			const auto parsed = std::from_chars(port.data(), end, number);
			if (parsed.ec == std::errc() && parsed.ptr == end && number && number <= 65535)
				result.push_back({name, host + ":" + std::to_string(number)});
		}
	}
	return result;
}

Preview::Preview(Kind selection) : kind(selection), mWorker([this] {
	try {
		ATHttp::Request request;
		request.url = kind == Kind::Games
			? "https://lobby.fujinet.online/games?platform=atari"
			: "https://fujinet.online/bbs/list/atari8/atascii";
		request.httpsOnly = true;
		request.timeoutMs = 8000;
		request.maxBodyBytes = 65536;
		request.cancel = &cancel;
		ATHttp::Response response;
		ATHttp::Get(request, response);
		if (response.status == 200 && response.error.empty()) {
			entries = Parse(kind, std::string(response.body.begin(), response.body.end()));
			if (entries.empty())
				error = "No listings to show. Try refreshing or open the Atari client.";
		} else {
			error = "Directory unavailable. Check your connection or try the Atari client.";
		}
	} catch (...) {
		error = "Could not read the public directory. Try refreshing.";
	}
	done.store(true, std::memory_order_release);
}) {}

Preview::~Preview() {
	cancel.store(true, std::memory_order_relaxed);
	if (mWorker.joinable())
		mWorker.join();
}
}
