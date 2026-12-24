#pragma once

// Hands button clicks from the window thread to the game thread.

#include <mutex>
#include <string>
#include <vector>

namespace EventQueue
{
	// One .txt file per event.
	inline const char* Folder = "E:\\retrac\\event-menu\\events";

	inline std::mutex Lock;
	inline std::vector<std::string> Requests;

	// A file path plays that event. An empty string stops and clears everything.
	inline void Push(const std::string& Path)
	{
		std::lock_guard<std::mutex> Guard(Lock);
		Requests.push_back(Path);
	}

	inline std::vector<std::string> Take()
	{
		std::lock_guard<std::mutex> Guard(Lock);
		std::vector<std::string> Taken;
		Taken.swap(Requests);
		return Taken;
	}
}
